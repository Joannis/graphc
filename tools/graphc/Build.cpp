#include "Build.h"
#include "../../lib/API/Internal.h"
#include "../../lib/API/SourceBuild.h"
#include "../Project.h"
#include "Console.h"
#include "Selection.h"
#include "graphc/API/JSON.h"
#include "graphc/Lowering/Accelerator.h"
#include "graphc/Lowering/Tensor.h"
#include "graphc/Packages/Native.h"
#include "graphc/Packages/Package.h"
#include "graphc/Runtime/Executable.h"
#include "graphc/Runtime/Library.h"
#include "graphc/Runtime/Output.h"
#include "graphc/Runtime/Service.h"
#include "graphc/Runtime/WebAssembly.h"
#include "graphc/Semantics/Module.h"
#include "graphc/Semantics/Tasks.h"
#include "graphc/Verification/Library.h"
#include <algorithm>
#include <cerrno>
#include <iostream>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/FileUtilities.h>
#include <llvm/Support/raw_ostream.h>
#include <poll.h>
#include <unistd.h>

namespace graphc {
namespace {
size_t readStream(std::span<char> buffer, std::chrono::steady_clock::time_point deadline) {
  using namespace std::chrono;
  for (;;) {
    auto wait = ceil<milliseconds>(deadline - steady_clock::now()).count();
    if (wait <= 0)
      throw Error("timeout", "stream input exceeded execution deadline");
    pollfd input{STDIN_FILENO, POLLIN, 0};
    int ready = ::poll(&input, 1, static_cast<int>(wait));
    if (ready > 0) {
      auto n = ::read(STDIN_FILENO, buffer.data(), buffer.size());
      if (n >= 0)
        return static_cast<size_t>(n);
    }
    if (ready && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)
      throw Error("input", "cannot read stdin");
  }
}

} // namespace
Input readInput() {
  std::string bytes;
  char chunk[16384];
  while (std::cin.read(chunk, sizeof(chunk)) || std::cin.gcount()) {
    bytes.append(chunk, static_cast<size_t>(std::cin.gcount()));
    if (bytes.size() > MaxInputBytes)
      throw Error("limit", "input exceeds 16 MiB");
  }
  if (std::cin.bad() || !std::cin.eof() || std::ferror(stdin))
    throw Error("input", "failed to read stdin");
  return Input(std::move(bytes));
}

namespace {
std::pair<std::string, bool> libraryArchive(Store &store, const Engine &build,
                                            const Target &target, const Value &policy,
                                            std::span<const CompiledUnit> units,
                                            std::string_view pin) {
  constexpr size_t ArchiveLimit = 16 * 1024 * 1024;
  if (build.cacheMode() != CacheMode::Persistent || units.size() > 4096 ||
      pin.size() > ArchiveLimit)
    return {staticLibrary(target, units, pin), false};
  size_t remaining = ArchiveLimit - pin.size();
  Array objects;
  for (const auto &unit : units) {
    if (unit.object.size() > remaining)
      return {staticLibrary(target, units, pin), false};
    remaining -= unit.object.size();
    objects.emplace_back(Array{unit.id.str(), unit.digest.hex()});
  }
  Engine cache(store, build.view());
  // The checked, materialized inputs are supplied by this build and pinned by
  // digest. No paths, caller-provided bytes or host linker enter this recipe.
  cache.define("native_archive", GRAPHC_NATIVE_ARCHIVE_VERSION,
               Object{{"target", target.identity()}, {"policy", policy}},
               [&](Context &ctx, NodeID, const Value &) {
                 auto bytes = staticLibrary(target, units, pin);
                 if (bytes.size() > ArchiveLimit)
                   ctx.nonReusable();
                 return bytes;
               });
  auto result = cache.run("native_archive", units.front().id,
                          Array{std::move(objects), hash("blob", pin).hex()});
  return {std::move(result.bytes), cache.stats("native_archive").reused > 0};
}

Object emit(const std::filesystem::path &directory, bool library,
            const std::vector<std::string> &languages, const std::vector<CompiledUnit> &units,
            Store &store, Engine &engine, const Target &target, const Value &policy,
            Digest digest, const ExportTable &exports, const Array &resolutions) {
  const auto &snapshot = engine.view();
  // Validate all host adapters before creating any files or directories.
  auto declarations = cHeader(engine, units);
  bindings::Files files;
  Object header{{"format", 1},
                {"kind", library ? "graphc-static-library" : "graphc-object-set"},
                {"digest", digest.hex()},
                {"header", "graphc.h"},
                {"guards", "graphc_guards.c"},
                {"target", target.identity()},
                {"units", units.size()}};
  Object packaged;
  bool memory = std::any_of(units.begin(), units.end(), [&](const CompiledUnit &unit) {
    return readSignature(snapshot, unit.id).effects.memory;
  });
  if (memory) {
    header["format"] = 2;
    header["memory_runtime"] = "graphc_memory.c";
  }
  if (!resolutions.empty()) {
    // Keep provenance with the build without making instruction selection
    // depend on search vocabulary or evidence metadata.
    header["format"] = 3;
    header["resolutions"] = resolutions;
    header["resolution_file"] = "resolutions.jsonl";
    std::string records;
    for (const auto &pin : resolutions) {
      auto id = NodeID::parse(pin.at("id").string());
      records += json(Object{{"id", pin.at("id")},
                             {"revision", pin.at("revision")},
                             {"manifest", snapshot.at(id).payload}}) +
                 "\n";
    }
    files["resolutions.jsonl"] = std::move(records);
  }
  if (library) {
    std::string pin;
    if (!languages.empty()) {
      if (exports.names.empty())
        throw Error("bind", "--bind requires public exports, declare a graphc.exports/1 "
                            "module");
      header["format"] = 4;
      auto binding = bindingInterface(snapshot, exports, units, target);
      pin = interfacePin(target, binding.at("pin").string());
      header["binding"] = std::move(binding);
    }
    auto [archive, reused] = libraryArchive(store, engine, target, policy, units, pin);
    packaged["archive_digest"] = hash("static-library", archive).hex();
    packaged["archive_bytes"] = archive.size();
    header.insert(packaged.begin(), packaged.end());
    header["archive"] = "libgraphc.a";
    packaged["archive_executions"] = reused ? 0 : 1;
    packaged["archive_reused"] = reused ? 1 : 0;
    files["libgraphc.a"] = std::move(archive);
  }
  std::map<NodeID, Array> aliases;
  if (!exports.names.empty()) {
    header["public_interface"] = exports.digest.hex();
    for (const auto &[label, binding] : exports.names)
      aliases[binding.target].emplace_back(Object{{"name", label},
                                                  {"c_function", cExportName(label)},
                                                  {"module", binding.module.str()},
                                                  {"default", exports.entry == label}});
  }
  Array manifest{std::move(header)};
  for (const auto &unit : units) {
    auto filename = objectFilename(unit.id);
    auto signature = readSignature(snapshot, unit.id);
    Array parameters;
    if (signature.effects.memory)
      parameters = Array{"GCMemory *"};
    else if (signature.effects.input)
      parameters = Array{"const uint8_t *", "uint64_t"};
    if (!signature.effects.memory && signature.effects.output)
      parameters.insert(parameters.end(), {"uint8_t *", "uint64_t", "uint64_t *"});
    for (const auto &param : signature.parameters)
      parameters.emplace_back(cType(param));
    Object item{{"id", unit.id.str()},
                {library ? "member" : "file", filename},
                {"interface", signature.value()},
                {"effects", signature.effects.value()},
                {"entry", hostSymbol(unit.id, signature.framed(), signature.effects)},
                {"c_params", std::move(parameters)},
                {"c_result", cType(signature.result)},
                {"c_function", cFunction(unit.id)},
                {"symbol", symbol(unit.id)},
                {"object", unit.digest.hex()},
                {"size", unit.object.size()}};
    if (auto it = aliases.find(unit.id); it != aliases.end())
      item["exports"] = std::move(it->second);
    manifest.emplace_back(std::move(item));
  }
  files["graphc.h"] = std::move(declarations);
  files["graphc_guards.c"] = cFailureHandler();
  if (memory)
    files["graphc_memory.c"] = cMemoryRuntime();
  std::map<std::string, bindings::Files> generated;
  for (const auto &language : languages)
    generated[language] = bindings::generate(language, manifest, files);

  std::error_code ec;
  if (!std::filesystem::create_directory(directory, ec))
    throw Error("file", ec ? ec.message() : "output directory already exists");
  for (const auto &[name, bytes] : files)
    writeExclusive(directory / name, bytes);
  if (!library)
    for (const auto &unit : units)
      writeExclusive(directory / objectFilename(unit.id), unit.object);
  for (const auto &[language, sources] : generated)
    for (const auto &[name, bytes] : sources) {
      auto path = directory / language / name;
      std::filesystem::create_directories(path.parent_path(), ec);
      if (ec)
        throw Error("file", "cannot create output: " + ec.message());
      writeExclusive(path, bytes);
    }
  std::string records;
  for (const auto &record : manifest)
    records += json(record) + "\n";
  // An interrupted export does not have a complete manifest.
  writeExclusive(directory / "manifest.jsonl", records);
  return packaged;
}
} // namespace

void writeExclusive(const std::filesystem::path &path, std::string_view bytes) {
  std::error_code ec;
  llvm::raw_fd_ostream out(path.string(), ec, llvm::sys::fs::CD_CreateNew);
  if (ec)
    throw Error("file", "cannot create output: " + ec.message());
  out.write(bytes.data(), bytes.size());
  out.close();
  if (out.has_error()) {
    out.clear_error();
    throw Error("file", "cannot write output");
  }
}

Value buildCommand(int argc, char **argv, std::optional<std::string> &raw) {
  bool run = std::string_view(argv[1]) == "run";
  Array arguments;
  if (run) {
    for (int i = 3; i < argc; ++i) {
      if (std::string_view(argv[i]) != "--")
        continue;
      for (int j = i + 1; j < argc; ++j)
        arguments.push_back(parseJSON(argv[j]));
      argc = i;
      break;
    }
  }
  ReadOptions read;
  BuildSelection build;
  bool project = !run && argv[2][0] == '-';
  auto options = read.parse(argc, argv, project ? 2 : 3, &build);
  if (!build.bindings.empty() && (run || !build.library))
    throw Error("usage", "--bind requires build --library NEW_DIR");
  if (build.service && (run || !build.executable))
    throw Error("usage", "--service requires build --exe NEW_FILE");
  if ((build.probe || build.adapterPolicy) && !build.native)
    throw Error("usage", "--probe and --adapter-policy require --native");
  if (build.probe && (build.service || build.adapterPolicy))
    throw Error("usage", "--probe requires a command without --adapter-policy");
  if (build.native && (run || !build.executable))
    throw Error("usage", "--native requires build --exe NEW_FILE");
  if (project && !build.service && !build.native)
    throw Error("usage", "specify a graph database or use --service or --native with --exe");
  if (!run && (build.standardInput || build.standardOutput || build.replay))
    throw Error("usage", "--stdin, --stdout and --replay require run");
  if ((build.lines || build.chunkBytes) && !build.streaming)
    throw Error("usage", "--lines and --chunk-bytes require --stream");
  if (build.streaming &&
      (!run || !build.standardInput || options.grants || build.replay || build.record))
    throw Error("usage", "--stream requires run --stdin without external calls");
  if (options.grants && build.replay)
    throw Error("usage", "choose --capabilities or --replay");
  if (build.record && !options.grants)
    throw Error("usage", "--record requires run with --capabilities");
  if (build.standardOutput)
    raw.emplace();
  if (run && (build.output || build.executable))
    throw Error("usage", "output flags are available with build");
  if ((run || build.executable) && !options.target.isNative())
    throw Error("target", "run and --exe require the native target, use build --out or "
                          "--library to cross-compile");
  auto database =
      project ? Project::discover({}).database : std::filesystem::path(pathArgument(argv[2]));
  if (!std::filesystem::is_regular_file(database))
    throw Error("database", "building requires an existing store");
  Store store(database);
  auto source = read.view.select(store);
  // Full verification and module projection have their own integrity gates.
  if (!read.requirePolicy && !read.view.module && !(run && options.grants))
    (void)packages::installed(source);
  Engine engine(store, read.view.project(source), options.cache);
  registerVerification(engine, options.target, options.runner, options.solver);
  auto exports = publicExports(engine);
  if (build.expectedInterface &&
      (exports.names.empty() || *build.expectedInterface != exports.digest))
    throw Error("interface_mismatch", "public interface does not match the pinned digest");
  bool tensors = build.root && library::is(engine.view().at(*build.root), tensor::Format);
  if ((build.shapes && !(tensors && build.wasm)) || (build.device && !run) ||
      (build.plan && !(run && tensors)))
    throw Error("usage", "--shapes requires a browser tensor build, --device requires run, "
                         "and --if-plan requires a tensor run");
  if (tensors && run) {
    if (build.standardInput || build.standardOutput || options.grants || build.replay ||
        build.streaming || build.record)
      throw Error("usage", "tensor execution takes only shaped arguments");
    Object request{
        {"id", build.root->str()}, {"args", std::move(arguments)}, {"verbose", read.verbose}};
    if (build.device)
      request["device"] = build.device;
    if (build.plan)
      request["if_plan"] = build.plan;
    auto result = api::runTensor(store, engine.view(), options, request, true).object();
    if (result.contains("results") && !result.contains("ok"))
      result["ok"] = true;
    read.view.describe(result, source);
    return result;
  }
  if (tensors) {
    if (!build.wasm)
      throw Error("usage", "select --wasm or --webgpu for a tensor build");
    read.requirePolicy = true;
  }
  if (!tensors && (run || build.entry || build.executable || build.wasm))
    build.root = !build.root && !exports.names.empty()
                     ? exports.resolve(build.entry)
                     : selectEntry(engine.view(), build.root, build.entry);
  std::string_view device = build.device ? build.device : "cpu";
  auto backend = deviceQuery(device);
  if (run && device != "cpu") {
    if (backend.empty())
      throw Error("device", "expected cpu, metal, metal_checked, adreno, cuda, rocm or qnn");
    if (build.standardInput || build.standardOutput || options.grants || build.replay ||
        build.streaming || build.record)
      throw Error("usage", "accelerator execution takes pure argument rows only");
  }
  ObjectReview review;
  BrowserReview browserReview;
  std::optional<Digest> approvedKernel, nativePins;
  if (read.requirePolicy) {
    auto report = verify(engine, options.policy, options.jobs);
    if (!report.ok()) {
      auto denied = report.value(engine, read.verbose).object();
      denied["triple"] = options.target.triple;
      read.view.describe(denied, source);
      return denied;
    }
    if (build.wasm)
      browserReview = report.reviewedBrowser(build.webgpu);
    else {
      if (!backend.empty())
        approvedKernel = report.reviewedShader(backend == "metal" ? "metal_checked" : backend,
                                               *build.root);
      review = report.reviewedObjects();
      if (build.executable && !build.service && !build.native && !options.grants &&
          engine.cacheMode() == CacheMode::Persistent)
        nativePins = api::workspace_graph::nativeExportPins(engine.view(), options, &report);
    }
  }
  // Both standalone adapters bake the arena budget into the executable.
  // Graph-only exports defer that choice to the eventual caller.
  std::optional<uint64_t> runtimeMemory;
  if (run || build.executable)
    runtimeMemory = options.runner.memoryBytes;
  std::optional<std::string_view> resolutionTarget;
  if (build.wasm)
    resolutionTarget = build.webgpu ? "webgpu" : "wasm32-unknown-unknown";
  else if (!backend.empty())
    resolutionTarget = backend;
  auto resolutions = library::checkResolutions(engine, options.policy, build.root,
                                               run && options.grants.has_value(),
                                               runtimeMemory, resolutionTarget);
  if (run) {
    auto checked = review.selection(engine, *build.root, options.jobs);
    if (options.grants)
      packages::checkProviderExecution(source, *build.root);
    auto sig = readSignature(engine.view(), *build.root);
    if (sig.effects.input != build.standardInput)
      throw Error("effects",
                  sig.effects.input ? "use --stdin to supply the input snapshot"
                                    : "this function does not accept --stdin",
                  build.root->str());
    if (build.standardOutput && !sig.effects.output)
      throw Error("effects", "--stdout requires the output effect", build.root->str());
    if (build.streaming) {
      if (arguments.size() != 1)
        throw Error("arity", "supply one initial state after --");
      StreamOptions settings;
      if (build.chunkBytes)
        settings.chunkBytes = *build.chunkBytes;
      settings.lines = build.lines;
      auto stream = options.runner.stream(engine, *build.root, arguments.front(), readStream,
                                          settings, checked ? &*checked : nullptr);
      engine.event("jit_link");
      auto result = stream.value().object();
      if (!resolutions.empty())
        result["resolutions"] = std::move(resolutions);
      result["ok"] = true;
      result["entry"] = build.root->str();
      result["snapshot"] = engine.view().digest().hex();
      result["stats"] = statistics(engine, read.verbose);
      read.view.describe(result, source);
      if (!exports.names.empty())
        result["public_interface"] = exports.digest.hex();
      if (read.requirePolicy)
        options.policy.identify(result, "verified_policy");
      if (raw)
        stream.copy(console::output);
      return result;
    }
    sig.validate(arguments);
    Value replay, recording;
    ExternalCalls calls;
    if (options.grants) {
      calls.live = &*options.grants;
      calls.recording = &recording;
    } else if (build.replay) {
      replay = optionDocument(build.replay, "replay");
      calls.replay = &replay;
      if (auto *summary = replay.find("external")) {
        calls.replay = replay.find("replay");
        if (!calls.replay || !summary->find("digest") ||
            summary->at("digest") != hash("replay", encode(*calls.replay)).hex())
          throw Error("replay", "missing recording or mismatched run digest");
      }
    }
    std::optional<Input> input;
    if (build.standardInput)
      input = readInput();
    // Reserve a private destination before a provider can produce side effects.
    // A failed execution leaves no recording.
    llvm::FileRemover cleanup;
    std::optional<llvm::raw_fd_ostream> file;
    if (build.record) {
      int fd;
      if (auto ec = llvm::sys::fs::openFileForWrite(
              build.record, fd, llvm::sys::fs::CD_CreateNew, llvm::sys::fs::OF_None, 0600))
        throw Error("file", "cannot create recording: " + ec.message());
      file.emplace(fd, true);
      cleanup.setFile(build.record);
    }
    std::string output;
    MemoryReport memory;
    Object accelerator;
    Value answer;
    if (backend.empty()) {
      answer = options.runner.execute(engine, *build.root, arguments, nullptr,
                                      input ? &*input : nullptr,
                                      sig.effects.output ? &output : nullptr,
                                      checked ? &*checked : nullptr, calls, &memory);
      engine.event("jit_link");
    } else {
      Runner::Row row(arguments);
      auto values = options.runner.executeAccelerator(
          engine, *build.root, {&row, 1}, device, accelerator, nullptr,
          checked ? &*checked : nullptr, approvedKernel);
      answer = std::move(values.front());
    }
    Object result{{"ok", true},
                  {"entry", build.root->str()},
                  {"result", std::move(answer)},
                  {"snapshot", engine.view().digest().hex()},
                  {"stats", statistics(engine, read.verbose)}};
    if (!accelerator.empty())
      result["accelerator"] = std::move(accelerator);
    calls.describe(result);
    if (auto tasks = taskSchedule(engine.view(), *build.root); !tasks.isNull())
      result["tasks"] = describeTasks(tasks);
    if (!resolutions.empty())
      result["resolutions"] = std::move(resolutions);
    if (sig.effects.memory)
      result["memory"] = memory.value();
    if (file) {
      *file << json(recording) << '\n';
      file->close();
      if (file->has_error()) {
        file->clear_error();
        throw Error("file", "cannot write recording");
      }
      cleanup.releaseFile();
      result.erase("replay");
      result["recorded"] = true;
    }
    read.view.describe(result, source);
    if (!exports.names.empty())
      result["public_interface"] = exports.digest.hex();
    if (input)
      result["input"] = input->identity();
    if (raw)
      *raw = std::move(output);
    else if (sig.effects.output)
      result["output"] = Output(std::move(output)).page();
    if (read.requirePolicy)
      options.policy.identify(result, "verified_policy");
    return result;
  }
  if (build.wasm) {
    std::optional<Value> shapes;
    if (build.shapes)
      shapes = parseJSON(build.shapes);
    auto module = tensors ? linkBrowserTensor(engine, *build.root,
                                              shapes ? &*shapes : nullptr, build.webgpu)
                  : build.webgpu ? linkWebGPU(engine, *build.root)
                                 : linkWebAssembly(engine, *build.root);
    browserReview.check(module);
    Object result{
        {"ok", true},
        {"entry", build.root->str()},
        {"browser", build.output->string()},
        {"target", build.webgpu ? "webgpu" : "wasm32-unknown-unknown"},
        {"snapshot", engine.view().digest().hex()},
        {"units", module.manifest.at("objects").object().size()},
        {"artifact", module.manifest.at((build.webgpu || tensors) ? "bundle" : "sha256")},
        {"bytes", module.bytes.size()},
        {"resolutions", std::move(resolutions)},
        {"link_executions", tensors ? module.manifest.at("kernels") : Value(1)},
        {"stats", statistics(engine, read.verbose)}};
    if (read.requirePolicy)
      options.policy.identify(result, "verified_policy");
    read.view.describe(result, source);
    publishBrowserModule(module, *build.output);
    return result;
  }
  bool materialize = build.output || build.executable;
  auto units = compileUnits(engine, build.root, options.jobs,
                            materialize ? UnitOutput::Object : UnitOutput::DigestOnly);
  if (units.empty())
    throw Error("empty", "no functions to build");
  for (auto &unit : units)
    review.check(unit.id, unit.digest);
  auto digest = api::workspace_graph::objectSet(engine.view(), options.target, units);
  Object result{{"ok", true},
                {"units", units.size()},
                {"artifact", digest.hex()},
                {"target", options.target.triple},
                {"snapshot", engine.view().digest().hex()},
                {"materialized", materialize},
                {"stats", statistics(engine, read.verbose)}};
  if (read.requirePolicy)
    options.policy.identify(result, "verified_policy");
  read.view.describe(result, source);
  if (!exports.names.empty())
    result["public_interface"] = exports.digest.hex();
  if (build.root) {
    result["entry"] = build.root->str();
    if (auto tasks = taskSchedule(engine.view(), *build.root); !tasks.isNull())
      result["tasks"] = describeTasks(tasks);
  }
  if (build.output)
    result.merge(emit(*build.output, build.library, build.bindings, units, store, engine,
                      options.target,
                      read.requirePolicy ? Value(options.policy.value()) : Value{}, digest,
                      exports, resolutions));
  if (!build.bindings.empty())
    result["bindings"] = Array(build.bindings.begin(), build.bindings.end());
  if (!resolutions.empty())
    result["resolutions"] = std::move(resolutions);
  if (build.executable) {
    NativeExecutable executable{};
    if (build.native) {
      auto policy = build.adapterPolicy
                        ? optionDocument(build.adapterPolicy, "adapter_policy")
                        : Value{};
      packages::Probe probe;
      if (build.probe) {
        auto request = optionDocument(build.probe, "adapter_probe");
        probe = [&, request = std::move(request)](const Value &resolution,
                                                  const NativeExecutable &program,
                                                  const auto &path) {
          result["conformance"] = packages::probeAdapters(engine, resolution, program, path,
                                                          request, options.runner.timeout);
        };
      }
      auto linked = packages::linkNative(
          source, engine, *build.root, units, options.target,
          optionDocument(build.native, "native_links"), *build.executable, build.service,
          options.runner.memoryBytes, false, nullptr, policy, probe);
      executable = linked.executable;
      result["adapter_trust"] = std::move(linked.trust);
      result["native"] = std::move(linked.resolution);
      // Detached checked links also consult the type query for the selected entry.
      result["stats"] = statistics(engine, read.verbose);
    } else if (!build.service && !options.grants &&
               engine.cacheMode() == CacheMode::Persistent) {
      auto pins = nativePins ? *nativePins
                             : api::workspace_graph::nativeExportPins(engine.view(), options,
                                                                      nullptr);
      executable = linkCachedExecutable(engine.view(), *build.root, units, *build.executable,
                                        options.runner.memoryBytes,
                                        {database, pins, engine.invocation()});
    } else {
      auto link = build.service ? linkService : linkExecutable;
      executable = link(engine.view(), *build.root, units, *build.executable,
                        options.runner.memoryBytes, nullptr);
    }
    if (build.service)
      result["service"] = ServiceFormat;
    if (readSignature(engine.view(), *build.root).effects.memory)
      result["memory_bytes"] = options.runner.memoryBytes;
    result["executable"] = executable.digest.hex();
    result["bytes"] = executable.bytes;
    executable.describe(result);
  }
  return result;
}
} // namespace graphc
