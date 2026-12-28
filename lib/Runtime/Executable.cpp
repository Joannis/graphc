#include "graphc/Runtime/Executable.h"
#include "HostObject.h"
#include "HostProcess.h"
#include "Hosts.h"
#include "Native.h"
#include "ObjectExport.h"
#include "graphc/API/JSON.h"
#include "graphc/Lowering/Accelerator.h"
#include "graphc/Lowering/GuardCodes.h"
#include "graphc/Lowering/Tensor.h"
#include "graphc/Runtime/Service.h"
#include "graphc/Runtime/WebAssembly.h"
#include "graphc/Semantics/Module.h"
#include "graphc/Semantics/Tasks.h"
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Program.h>
#include <llvm/Support/SHA256.h>
#include <llvm/TargetParser/Triple.h>
#include <poll.h>
#include <set>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace graphc {
namespace {
using Path = std::filesystem::path;

void check(int error) {
  if (error)
    throw Error("link", std::strerror(error));
}

struct Workspace {
  Path directory;
  explicit Workspace(const Path &parent) {
    auto pattern = (parent / ".graphc-link-XXXXXX").string();
    auto *created = mkdtemp(pattern.data());
    if (!created)
      check(errno);
    directory = created;
  }
  Workspace(const Workspace &) = delete;
  ~Workspace() {
    std::error_code ec;
    std::filesystem::remove_all(directory, ec);
  }
  void write(const std::string &name, std::string_view contents) const {
    std::ofstream out(directory / name, std::ios::binary);
    out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    out.close();
    if (!out)
      throw Error("file", "cannot stage linker input");
  }
  std::string diagnostics() const {
    std::ifstream input(directory / "diagnostics");
    std::string text(4096, '\0');
    input.read(text.data(), text.size());
    text.resize(input.gcount());
    for (char &c : text)
      if ((c < ' ' && c != '\n') || c > '~')
        c = '?';
    return text.empty() ? "host C driver failed" : text;
  }
};

void driverOptions(std::vector<std::string> &arguments, [[maybe_unused]] bool instrument,
                   [[maybe_unused]] bool native) {
#ifdef GRAPHC_SANITIZED
  if (instrument) {
    arguments.emplace_back("-fsanitize=address,undefined");
    arguments.emplace_back("-fno-sanitize-recover=all");
    arguments.emplace_back("-fno-omit-frame-pointer");
  }
#endif
#ifdef __APPLE__
  if (native)
    arguments.emplace_back("-mmacosx-version-min=14.0");
#endif
  (void)arguments;
}

// Run a fixed host tool with a private working directory. No shell, user
// scripts or flags from a graph, manifest or adapter declaration.
void driver(const Workspace &work, std::vector<std::string> arguments, bool instrument,
            bool native = true, bool capture = false) {
  detail::posix::Spawn setup;
  check(setup.init());
  auto *files = &setup.files;
  auto *options = &setup.attributes;
  short flags = POSIX_SPAWN_SETPGROUP;
#ifdef __APPLE__
  flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#else
  check(posix_spawn_file_actions_addclosefrom_np(files, 3));
#endif
  check(posix_spawnattr_setflags(options, flags));
  check(posix_spawnattr_setpgroup(options, 0));
#if defined(__APPLE__) && __MAC_OS_X_VERSION_MIN_REQUIRED >= 260000
  check(posix_spawn_file_actions_addchdir(files, work.directory.c_str()));
#else
  check(posix_spawn_file_actions_addchdir_np(files, work.directory.c_str()));
#endif
  check(posix_spawn_file_actions_addopen(files, STDIN_FILENO, "/dev/null", O_RDONLY, 0));
  check(posix_spawn_file_actions_addopen(
      files, STDOUT_FILENO, capture ? "stdout" : "/dev/null",
      capture ? O_WRONLY | O_CREAT | O_EXCL : O_WRONLY, 0600));
  check(posix_spawn_file_actions_addopen(files, STDERR_FILENO, "diagnostics",
                                         O_WRONLY | O_CREAT | O_EXCL, 0600));
  driverOptions(arguments, instrument, native);
  std::vector<char *> argv;
  for (auto &arg : arguments)
    argv.push_back(arg.data());
  argv.push_back(nullptr);
  char path[] = "PATH=/usr/bin:/bin", locale[] = "LC_ALL=C", temporary[] = "TMPDIR=.";
  char *env[] = {path, locale, temporary, nullptr};
  pid_t pid;
  check(posix_spawn(&pid, argv.front(), files, options, argv.data(), env));
  detail::posix::Child child(pid, true);
  check(setup.finish());
  using namespace std::chrono;
  auto deadline = steady_clock::now() + seconds(120);
  int status = 0;
  while (child.pid > 0) {
    int rc = child.pollExit(status);
    if (rc && rc != EINTR)
      check(rc);
    if (child.pid <= 0)
      break;
    if (steady_clock::now() >= deadline)
      throw Error("link_timeout", "host C driver did not exit in 120 seconds");
    if (rc != EINTR)
      check(detail::posix::delay(5));
  }
  if (!WIFEXITED(status) || WEXITSTATUS(status))
    throw Error("link", work.diagnostics());
}

Digest sha256(llvm::StringRef bytes) {
  return {
      llvm::SHA256::hash({reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size()})};
}

std::string fingerprint(const Path &path) {
  auto file = llvm::MemoryBuffer::getFile(path.string(), false, false);
  if (!file)
    throw Error("toolchain",
                "cannot read native toolchain input: " + path.filename().string());
  return sha256((*file)->getBuffer()).hex();
}

std::string probeTool(const Workspace &work, std::vector<std::string> args) {
  Workspace probe(work.directory);
  driver(probe, std::move(args), false, false, true);
  auto file =
      llvm::MemoryBuffer::getFile((probe.directory / "stdout").string(), false, false);
  if (!file || (*file)->getBufferSize() > 4096)
    throw Error("toolchain", "invalid native toolchain query output");
  return (*file)->getBuffer().trim().str();
}

Object nativeToolchain(const Workspace &work) {
  Object tools{{"cc", fingerprint("/usr/bin/cc")}};
  auto identify = [&](std::string_view name, bool required) {
    auto path = probeTool(work, {"/usr/bin/cc", "-print-prog-name=" + std::string(name)});
    if (!Path(path).is_absolute()) {
      auto resolved = llvm::sys::findProgramByName(path, {"/usr/bin", "/bin"});
      if (!resolved && !required)
        return;
      if (!resolved)
        throw Error("toolchain", "cannot locate native tool: " + std::string(name));
      path = *resolved;
    }
    tools[std::string(name)] = fingerprint(path);
  };
  identify("ld", true);
#ifdef __APPLE__
  tools["clang"] = fingerprint(probeTool(work, {"/usr/bin/xcrun", "--find", "clang"}));
  auto sdk = Path(probeTool(work, {"/usr/bin/xcrun", "--show-sdk-path"}));
  tools["sdk"] = fingerprint(sdk / "SDKSettings.json");
  tools["sdk_version"] = probeTool(work, {"/usr/bin/xcrun", "--show-sdk-version"});
#else
  identify("as", true);
  identify("cc1", false);
  identify("collect2", false);
  for (const auto *name : {"crt1.o", "Scrt1.o", "crti.o", "crtn.o", "crtbeginS.o",
                           "crtendS.o", "libc.so", "libgcc.a", "libgcc_s.so"}) {
    auto path = probeTool(work, {"/usr/bin/cc", std::string("-print-file-name=") + name});
    if (Path(path).is_absolute())
      tools[name] = fingerprint(path);
  }
#endif
  return tools;
}

void link(const Workspace &work, bool service, const host::NativePlan *plan,
          Object *receipt) {
  std::vector<std::string> arguments{"/usr/bin/cc", "-std=c11",   "-O2", "-g0",
                                     "driver.c",    "@units.rsp", "-o",  "program"};
  if (receipt) {
    auto flags = arguments;
    driverOptions(flags, service || plan, true);
    (*receipt)["arguments"] = Array(flags.begin() + 1, flags.end());
    (*receipt)["toolchain"] = nativeToolchain(work);
    (*receipt)["libraries"] =
        plan ? Array(plan->libraries.begin(), plan->libraries.end()) : Array{};
  }
  if (plan) {
    for (const auto &directory : plan->libraryDirectories)
      arguments.push_back("-L" + directory);
    for (const auto &name : plan->libraries)
      arguments.push_back("-l" + name);
  }
  driver(work, std::move(arguments), service || plan);
}

} // namespace

namespace {
struct WasmPart {
  std::string bytes;
  Digest output;
};
template <class Read, class Query>
BrowserModule linkBrowser(NodeID entry, const Signature &sig, Read read, Query query) {
#ifndef GRAPHC_WASM_LD
  (void)sig;
  (void)read;
  (void)query;
  throw Error("wasm", "configure GraphC with wasm-ld to link browser modules", entry.str());
#else
  Workspace work(std::filesystem::temp_directory_path());
  std::set<NodeID> closure;
  std::vector<NodeID> pending{entry};
  while (!pending.empty()) {
    auto id = pending.back();
    pending.pop_back();
    if (!closure.insert(id).second)
      continue;
    if (closure.size() > 256)
      throw Error("limit", "browser application exceeds 256 functions", entry.str());
    for (auto edge : read(id).dependencies)
      if (edge.kind == DependencyKind::Implementation)
        pending.push_back(edge.target);
  }
  std::string units;
  Object objects;
  size_t budget = 64 * 1024 * 1024;
  for (auto id : closure) {
    auto obj = query("wasm_object", id);
    if (obj.bytes.size() > budget)
      throw Error("limit", "WebAssembly objects exceed 64 MiB", entry.str());
    budget -= obj.bytes.size();
    auto file = id.str() + ".o";
    work.write(file, obj.bytes);
    objects.emplace(id.str(), Object{{"digest", obj.output.hex()},
                                     {"revision", read(id).revision.hex()}});
    units += file + "\n";
  }
  auto bridge = query("wasm_bridge", entry);
  work.write("bridge.o", bridge.bytes);
  work.write("units.rsp", units);
  // All arguments and file names are fixed or generated from canonical UUIDs.
  // Leave no WASI, libc or host imports. Guards write a record then trap.
  driver(work,
         {GRAPHC_WASM_LD, "--no-entry", "--export=graphc_run", "--export=graphc_status",
          "--export=__heap_base", "--export-memory", "--strip-all", "--stack-first", "-z",
          "stack-size=4194304", "--max-memory=67108864", "-o", "app.wasm", "bridge.o",
          "@units.rsp"},
         false, false);
  auto file =
      llvm::MemoryBuffer::getFile((work.directory / "app.wasm").string(), false, false);
  if (!file || (*file)->getBufferSize() > 16 * 1024 * 1024 ||
      !(*file)->getBuffer().starts_with(llvm::StringRef("\0asm\1\0\0\0", 8)))
    throw Error("wasm", "invalid module or exceeds 16 MiB", entry.str());
  auto bytes = (*file)->getBuffer();
  Digest checksum{
      llvm::SHA256::hash({reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size()})};
  Array reasons;
  for (auto reason : GuardReasons)
    reasons.emplace_back(reason);
  Object manifest{{"format", "graphc.wasm/1"},
                  {"entry", entry.str()},
                  {"signature", sig.description()},
                  {"target", "wasm32-unknown-unknown"},
                  {"semantics", SemanticsVersion},
                  {"guards", std::move(reasons)},
                  {"input_words", sig.inputWidth()},
                  {"result_words", sig.result.width()},
                  {"objects", std::move(objects)},
                  {"bridge", bridge.output.hex()},
                  {"sha256", checksum.hex()},
                  {"bytes", bytes.size()},
                  {"adapter", hash("blob", host::BrowserAdapter).hex()}};
  return {bytes.str(), std::move(manifest), {{entry, {0, bytes.size()}}}};
#endif
}
} // namespace

BrowserModule linkWebAssembly(Engine &engine, NodeID entry) {
  return linkBrowser(
      entry, readSignature(engine.view(), entry, true),
      [&](NodeID id) -> const Node & { return engine.view().at(id); },
      [&](std::string_view kind, NodeID id) { return engine.run(kind, id); });
}

void registerBrowserLink(Engine &engine) {
#ifdef GRAPHC_WASM_LD
  constexpr auto linker = GRAPHC_WASM_LD_ID;
#else
  constexpr auto linker = "unavailable";
#endif
  engine.define("wasm_link", GRAPHC_WASM_LINK_VERSION,
                Object{{"target", "wasm32-unknown-unknown"}, {"linker", linker}},
                [](Context &ctx, NodeID id, const Value &) {
                  auto module = linkBrowser(
                      id, readSignature(ctx, id, true),
                      [&](NodeID node) { return ctx.read(node); },
                      [&](std::string_view kind, NodeID node) {
                        auto bytes = ctx.query(kind, node);
                        auto digest = hash("blob", bytes);
                        return WasmPart{std::move(bytes), digest};
                      });
                  ctx.event("validation_link");
                  return std::move(module.bytes);
                });
}

BrowserModule linkWebGPU(Engine &engine, NodeID entry) {
  // Both outputs come from one immutable snapshot. The browser checks the
  // shader against the linked reference at every actual input.
  auto code = engine.run("wgsl", entry);
  auto linked = linkWebAssembly(engine, entry);
  auto &manifest = linked.manifest;
  Digest digest{llvm::SHA256::hash(
      {reinterpret_cast<const uint8_t *>(code.bytes.data()), code.bytes.size()})};
  manifest["format"] = "graphc.webgpu/1";
  manifest["layout"] = acceleratorLayout(readSignature(engine.view(), entry));
  manifest["kernel"] = code.output.hex();
  manifest["shader_sha256"] = digest.hex();
  manifest["shader"] = std::move(code.bytes);
  manifest["worker"] = hash("blob", host::BrowserWorker).hex();
  manifest["page"] = hash("blob", browserPage()).hex();
  manifest["bundle"] = hash("browser-gpu/1", encode(manifest)).hex();
  return linked;
}

BrowserModule linkBrowserTensor(Engine &engine, NodeID entry, const Value *shapes,
                                bool webgpu) {
  auto &graph = engine.view();
  auto &node = graph.at(entry);
  Object request;
  if (shapes)
    request["shapes"] = *shapes;
  auto lowered = engine.run("tensor_layout", entry, request);
  auto layout = decode(lowered.bytes);
  Array concrete, inputs, outputs;
  for (auto &input : node.payload.at("inputs").array())
    concrete.push_back(input.at("shape"));
  auto plan = tensor::specialize(graph, node.payload, shapes ? shapes->array() : concrete);
  if (plan.value() != layout)
    throw Error("stale_plan", "tensor layout differs from the graph", entry.str());

  auto &table = layout.at("buffers").array();
  for (size_t i = 0; i < plan.inputs; ++i)
    inputs.push_back(table.at(i));
  for (size_t i : plan.outputs)
    outputs.push_back(table.at(i));
  auto target = webgpu ? "webgpu" : "wasm32-unknown-unknown";
  std::string programs;
  Array kernels;
  Object objects;
  std::map<NodeID, BrowserModule::Image> images;
  constexpr size_t limit = 16 * 1024 * 1024, maxDescription = 4 * 1024 * 1024;
  size_t description = 0;
  for (auto kernel : tensor::kernels(node.payload)) {
    auto part = webgpu ? linkWebGPU(engine, kernel) : linkWebAssembly(engine, kernel);
    description += json(part.manifest).size();
    if (description > maxDescription || part.bytes.size() > limit - programs.size())
      throw Error("limit", "browser tensor kernels exceed bundle limits", entry.str());
    images.emplace(kernel, BrowserModule::Image{programs.size(), part.bytes.size()});
    auto &linked = part.manifest.at("objects").object();
    objects.insert(linked.begin(), linked.end());
    kernels.emplace_back(std::move(part.manifest));
    programs += part.bytes;
  }
  auto count = kernels.size();
  auto header = json(Object{{"entry", entry.str()},
                            {"target", target},
                            {"layout", std::move(layout)},
                            {"kernels", std::move(kernels)}});
  if (header.size() > maxDescription || header.size() + 8 + programs.size() > limit)
    throw Error("limit", "browser tensor program exceeds bundle limits", entry.str());
  std::string data = "GCT\1";
  for (int shift = 24; shift >= 0; shift -= 8)
    data.push_back(static_cast<char>((header.size() >> shift) & 255));
  data += header;
  for (auto &[id, image] : images)
    image.offset += data.size();
  data += programs;

  Digest digest{
      llvm::SHA256::hash({reinterpret_cast<const uint8_t *>(data.data()), data.size()})};
  Object manifest{{"format", TensorBrowserFormat},
                  {"entry", entry.str()},
                  {"revision", node.revision.hex()},
                  {"signature", Object{{"inputs", std::move(inputs)},
                                       {"outputs", std::move(outputs)},
                                       {"effects", Array{}}}},
                  {"target", target},
                  {"semantics", SemanticsVersion},
                  {"layout", lowered.output.hex()},
                  {"objects", std::move(objects)},
                  {"kernels", count},
                  {"bytes", data.size()},
                  {"sha256", digest.hex()},
                  {"adapter", hash("blob", host::BrowserAdapter).hex()},
                  {"worker", hash("blob", host::BrowserWorker).hex()},
                  {"page", hash("blob", browserPage()).hex()}};
  manifest["bundle"] = hash("tensor/browser/1", encode(manifest)).hex();
  return {std::move(data), std::move(manifest), std::move(images)};
}

std::map<NodeID, Digest> BrowserModule::shaderArtifacts() const {
  std::map<NodeID, Digest> result;
  auto visit = [&](const Object &kernel) {
    auto entry = NodeID::parse(kernel.at("entry").string());
    auto digest = hash("blob", kernel.at("shader").string());
    if (kernel.at("format") != "graphc.webgpu/1" || kernel.at("kernel") != digest.hex() ||
        !images.contains(entry) || !result.emplace(entry, digest).second)
      throw Error("nonreproducible", "unexpected browser shader", entry.str());
  };
  if (manifest.at("format") == TensorBrowserFormat) {
    auto data = std::string_view(bytes);
    if (data.size() < 8 || !data.starts_with("GCT\1"))
      throw Error("nonreproducible", "invalid tensor browser header");
    size_t size = 0;
    for (size_t i = 4; i < 8; ++i)
      size = (size << 8) | uint8_t(data[i]);
    if (size > data.size() - 8 || size > 4 * 1024 * 1024)
      throw Error("nonreproducible", "invalid tensor browser header size");
    auto header = parseDocument(data.substr(8, size));
    size_t cursor = 8 + size;
    for (auto &kernel : header.at("kernels").array()) {
      visit(kernel.object());
      auto &image = images.at(NodeID::parse(kernel.at("entry").string()));
      if (image.offset != cursor || image.length != kernel.at("bytes").unsignedInteger() ||
          image.length > data.size() - cursor)
        throw Error("nonreproducible", "invalid tensor module range");
      cursor += image.length;
    }
    if (cursor != data.size())
      throw Error("nonreproducible", "extra tensor module bytes");
  } else
    visit(manifest);
  if (result.size() != images.size())
    throw Error("nonreproducible", "missing browser shader");
  return result;
}

std::string_view browserAdapter() { return host::BrowserAdapter; }
std::string_view browserPage() { return host::BrowserPage; }

void publishBrowserModule(const BrowserModule &module, const Path &directory) {
  if (directory.empty() || directory.string().find('\0') != std::string::npos)
    throw Error("file", "invalid browser output directory");
  Workspace staged(std::filesystem::absolute(directory).parent_path());
  auto fileName =
      module.manifest.at("format") == TensorBrowserFormat ? "kernels.bin" : "app.wasm";
  staged.write(fileName, module.bytes);
  staged.write("manifest.json", json(module.manifest) + "\n");
  staged.write("graphc.mjs", browserAdapter());
  staged.write("worker.mjs", host::BrowserWorker);
  staged.write("index.html", browserPage());
  if (mkdir(directory.c_str(), 0700))
    throw Error("file",
                "cannot create new browser directory: " + std::string(std::strerror(errno)));
  for (auto file : {fileName, "manifest.json", "graphc.mjs", "worker.mjs", "index.html"}) {
    std::error_code ec;
    std::filesystem::create_hard_link(staged.directory / file, directory / file, ec);
    if (ec)
      throw Error("file", "cannot publish browser module: " + ec.message());
  }
}

Digest host::compileAdapter(std::string_view source, const Path &destination,
                            std::span<const std::string> includes, const std::string &symbol,
                            const std::function<void(std::string_view)> &checkImports) {
  auto output = std::filesystem::absolute(destination);
  if (std::filesystem::exists(std::filesystem::symlink_status(output)))
    throw Error("file", "adapter destination already exists");
  Workspace work(output.parent_path());
  std::filesystem::create_directories(work.directory / "graphc" / "Runtime");
  work.write("graphc/Runtime/NativeBinding.h", NativeHeader);
  work.write("graphc/Runtime/NativeOptions.h", OptionsHeader);
  work.write("graphc/Runtime/Transport.h", TransportHeader);
  work.write("adapter.c", source);
  std::vector<std::string> args{"/usr/bin/cc", "-std=c11", "-O2",      "-g0", "-Wall",
                                "-Wextra",     "-Werror",  "-fPIC",    "-I.", "-c",
                                "adapter.c",   "-o",       "adapter.o"};
  for (const auto &path : includes)
    args.push_back("-I" + path);
  driver(work, std::move(args), true);
  auto obj = work.directory / "adapter.o";
  auto file = llvm::MemoryBuffer::getFile(obj.string(), false, false);
  if (!file || (*file)->getBufferSize() > 16 * 1024 * 1024)
    throw Error("file", "invalid adapter object or larger than 16 MiB");
  auto data = (*file)->getBuffer();
  requireExport(llvm::Triple{Target::native().triple}, (*file)->getMemBufferRef(), symbol);
  checkImports(data);
  Digest digest{
      llvm::SHA256::hash({reinterpret_cast<const uint8_t *>(data.data()), data.size()})};
  std::error_code ec;
  std::filesystem::create_hard_link(obj, output, ec);
  if (ec)
    throw Error("file", "cannot create new adapter object: " + ec.message());
  return digest;
}

NodeID selectEntry(const Snapshot &snapshot, std::optional<NodeID> root,
                   std::optional<std::string_view> requested) {
  if (root && requested)
    throw Error("usage", "choose one of --root UUID or --entry NAME");
  if (root) {
    (void)readSignature(snapshot, *root);
    return *root;
  }
  auto exports = publicExports(snapshot);
  if (!exports.names.empty())
    return exports.resolve(requested);
  auto functions = snapshot.search("", {SearchMode::ID, NodeKind::Function, 0, 1});
  if (!functions.total)
    throw Error("empty", "no functions to run");
  if (functions.total == 1 && !requested)
    return functions.ids.front();
  auto matches = snapshot.search(requested.value_or("main"),
                                 {SearchMode::Name, NodeKind::Function, 0, 1});
  if (matches.total > 1)
    throw Error("ambiguous_entry", "multiple matching functions, use --root UUID");
  if (!matches.total)
    throw Error("missing_entry", "select a function with --entry NAME or --root UUID");
  return matches.ids.front();
}

// Read only the operator-selected file and stage these exact bytes after
// checking the pin. The linker never reopens the original path.
std::string host::readAdapter(const std::string &path, Digest expected) {
  if (!path.starts_with('/') || path.find('\0') != std::string::npos || path.size() > 4096)
    throw Error("native_links", "expected an absolute adapter object path");
  detail::posix::Descriptor file(open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC));
  struct stat info{};
  if (file.fd < 0 || fstat(file.fd, &info) || !S_ISREG(info.st_mode) || info.st_size < 1 ||
      info.st_size > 16 * 1024 * 1024)
    throw Error("native_links", "expected a regular adapter object of at most 16 MiB");
  std::string bytes(static_cast<size_t>(info.st_size), '\0');
  for (size_t readBytes = 0; readBytes < bytes.size();) {
    auto n = read(file.fd, bytes.data() + readBytes, bytes.size() - readBytes);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      throw Error("native_links", "cannot read adapter object");
    readBytes += static_cast<size_t>(n);
  }
  if (file.finish())
    throw Error("native_links", "cannot close adapter object");
  if (llvm::SHA256::hash({reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size()}) !=
      expected.bytes)
    throw Error("native_digest", "native adapter SHA-256 does not match");
  requireNative(bytes, {});
  return bytes;
}

static NativeExecutable linkProgram(const Snapshot &snapshot, NodeID entry,
                                    std::span<const CompiledUnit> units,
                                    const Path &destination, size_t memoryBytes, bool service,
                                    const host::NativePlan *plan, Object *receipt) {
  if (memoryBytes > MaxMemoryBytes)
    throw Error("limit", "memory budget exceeds 128 MiB");
  if (destination.empty() || destination.string().find('\0') != std::string::npos)
    throw Error("file", "invalid executable destination");
  auto output = std::filesystem::absolute(destination);
  if (std::filesystem::symlink_status(output).type() != std::filesystem::file_type::not_found)
    throw Error("file", "output path already exists");
  Workspace work(output.parent_path());
  auto adapter = service ? host::serviceAdapter : host::adapter;
  auto sig = readSignature(snapshot, entry);
  auto tasks = taskSchedule(snapshot, entry);
  if (!tasks.isNull() && (service || plan))
    throw Error("task_group", "task entries cannot have native bindings or a service host",
                entry.str());
  auto source = tasks.isNull() ? adapter(entry, sig, memoryBytes, plan)
                               : host::taskAdapter(entry, sig, tasks);
  work.write("driver.c", source);
  std::string list;
  Array objects, adapters;
  for (auto &unit : units) {
    if (unit.object.empty() || unit.object.size() != unit.size ||
        hash("blob", unit.object) != unit.digest)
      throw Error("object", "missing or invalid object bytes", unit.id.str());
    host::requireNative(unit.object, unit.id);
    auto filename = symbol(unit.id) + ".o";
    work.write(filename, unit.object);
    list += filename + "\n";
    if (receipt)
      objects.emplace_back(
          Object{{"id", unit.id.str()}, {"digest", unit.digest.hex()}, {"bytes", unit.size}});
  }
  if (plan)
    for (size_t i = 0; i < plan->objects.size(); ++i) {
      auto name = "adapter_" + std::to_string(i) + ".o";
      work.write(name, plan->objects[i]);
      list += name + "\n";
      if (receipt)
        adapters.emplace_back(sha256(plan->objects[i]).hex());
    }
  work.write("units.rsp", list);
  link(work, service, plan, receipt);
  auto program = work.directory / "program";
  auto file = llvm::MemoryBuffer::getFile(program.string(), false, false);
  if (!file)
    throw Error("file", "cannot read linked executable");
  auto digest = hash("executable", (*file)->getBuffer());
  if (receipt) {
    (*receipt)["driver"] = sha256(source).hex();
    (*receipt)["objects"] = std::move(objects);
    (*receipt)["adapters"] = std::move(adapters);
    (*receipt)["sha256"] = sha256((*file)->getBuffer()).hex();
  }
  if (plan && plan->beforePublish) {
    auto size = (*file)->getBufferSize();
    plan->beforePublish(program, {digest, size});
    auto after = llvm::MemoryBuffer::getFile(program.string(), false, false);
    if (!after || (*after)->getBufferSize() != size ||
        hash("executable", (*after)->getBuffer()) != digest)
      throw Error("adapter_probe", "candidate executable changed during the probe");
  }
  std::error_code ec;
  std::filesystem::create_hard_link(program, output, ec);
  if (ec)
    throw Error("file", "cannot publish new executable: " + ec.message());
  return {digest, (*file)->getBufferSize()};
}

NativeExecutable linkExecutable(const Snapshot &snapshot, NodeID entry,
                                std::span<const CompiledUnit> units, const Path &destination,
                                size_t memoryBytes, Object *receipt) {
  return linkProgram(snapshot, entry, units, destination, memoryBytes, false, nullptr,
                     receipt);
}

NativeExecutable linkService(const Snapshot &snapshot, NodeID entry,
                             std::span<const CompiledUnit> units, const Path &destination,
                             size_t memoryBytes, Object *receipt) {
  return linkProgram(snapshot, entry, units, destination, memoryBytes, true, nullptr,
                     receipt);
}

NativeExecutable host::linkBound(const Snapshot &snapshot, NodeID entry,
                                 std::span<const CompiledUnit> units, const NativePlan &plan,
                                 const Path &destination, bool service, size_t memoryBytes,
                                 Object *receipt) {
  return linkProgram(snapshot, entry, units, destination, memoryBytes, service, &plan,
                     receipt);
}

} // namespace graphc
