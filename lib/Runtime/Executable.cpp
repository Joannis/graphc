#include "graphc/Runtime/Executable.h"
#include "HostObject.h"

#include "ExecutableCache.h"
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
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <llvm/ADT/ScopeExit.h>
#ifdef __linux__
#include <llvm/Object/ELF.h>
#endif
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
  std::string diagnostics(const std::string &name) const {
    std::ifstream input(directory / name);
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
            bool native = true, bool capture = false, std::string_view stage = {},
            const InvocationControl *control = nullptr) {
  if (control)
    control->check();
  auto diagnostics = std::string(stage) + "diagnostics";
  auto standardOutput = std::string(stage) + "stdout";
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
      files, STDOUT_FILENO, capture ? standardOutput.c_str() : "/dev/null",
      capture ? O_WRONLY | O_CREAT | O_EXCL : O_WRONLY, 0600));
  check(posix_spawn_file_actions_addopen(files, STDERR_FILENO, diagnostics.c_str(),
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
    if (control)
      control->check();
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
    throw Error("link", work.diagnostics(diagnostics));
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

std::string probeTool(const Workspace &work, std::vector<std::string> args,
                      const InvocationControl *control = nullptr, size_t limit = 4096) {
  Workspace probe(work.directory);
  driver(probe, std::move(args), false, false, true, {}, control);
  auto file =
      llvm::MemoryBuffer::getFile((probe.directory / "stdout").string(), false, false);
  if (!file || (*file)->getBufferSize() > limit)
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

void link(const Workspace &work, bool service, const host::NativePlan *plan, Object *receipt,
          const InvocationControl *control = nullptr) {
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
  driver(work, std::move(arguments), service || plan, true, false, {}, control);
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

namespace {
using Clock = std::chrono::steady_clock;
namespace cache = host::executable_cache;

uint64_t elapsed(Clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
}

std::string readStaged(const Workspace &work, std::string_view name, size_t limit) {
  auto file = llvm::MemoryBuffer::getFile((work.directory / name).string(), false, false);
  if (!file || (*file)->getBufferSize() > limit)
    return {};
  return (*file)->getBuffer().str();
}

struct HostToolchain {
  Path clang, ld, sdk, developer;
  Object inputs;
};

#ifndef __linux__
// Apple's default cc shim selects the active developer installation. Only the
// standard Xcode driver and SDK layout is covered by this local recipe. Tool
// variants and affected system libraries must be identified before reuse.
std::optional<HostToolchain> cacheToolchain() {
#ifdef __APPLE__
  try {
    Path selector = "/var/db/xcode_select_link";
    std::error_code ec;
    auto developer = std::filesystem::canonical(selector, ec);
    if (ec)
      return {};
    auto tools = developer / "Toolchains/XcodeDefault.xctoolchain/usr";
    auto sdk = developer / "Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk";
    HostToolchain result{tools / "bin/clang", tools / "bin/ld", sdk, developer, {}};
    const Path required[]{selector,
                          "/usr/bin/cc",
                          "/usr/bin/xcrun",
                          "/System/Library/CoreServices/SystemVersion.plist",
                          result.clang,
                          result.ld,
                          tools / "lib/libLTO.dylib",
                          tools / "lib/libtapi.dylib",
                          tools / "lib/libcodedirectory.dylib",
                          tools / "lib/libswiftDemangle.dylib",
                          sdk / "SDKSettings.json",
                          sdk / "usr/lib/libSystem.tbd"};
    for (const auto &path : required) {
      auto identity = cache::localIdentity(path);
      if (identity.isNull())
        return {};
      result.inputs.emplace(path.string(), std::move(identity));
    }
    for (const Path &dir : {Path("/usr/local/lib"), sdk / "usr/local/lib", sdk / "usr/lib"}) {
      auto identity = cache::localIdentity(dir);
      // A local search directory can shadow SDK libraries and their
      // reexports. Leave that configuration to the normal fresh linker.
      if (dir != sdk / "usr/lib" && !identity.isNull())
        return {};
      result.inputs.emplace(dir.string(), std::move(identity));
    }
    return result;
  } catch (const Error &) {
    return {};
  }
#else
  return {};
#endif
}

bool printedPath(std::string_view command, std::string_view flag, const Path &path) {
  auto option = " " + std::string(flag) + " ";
  return command.find(option + path.string() + " ") != command.npos ||
         command.find(option + '"' + path.string() + '"' + " ") != command.npos;
}

std::optional<Object> linkedInputs(const Workspace &work, const HostToolchain &tools,
                                   timespec started) {
  try {
    auto diagnostics = readStaged(work, "link-diagnostics", 128 * 1024);
    if (diagnostics.find("\n \"" + tools.ld.string() + "\" ") == std::string::npos ||
        !printedPath(diagnostics, "-syslibroot", tools.sdk))
      return {};
    auto trace = readStaged(work, "link-stdout", 256 * 1024);
    Object inputs;
    bool system = false;
    for (llvm::StringRef rows(trace); !rows.empty();) {
      auto [line, remaining] = rows.split('\n');
      rows = remaining;
      if (!line.starts_with('/')) {
        if (line == "driver.o" || (line.starts_with("graphc_fn_") && line.ends_with(".o")))
          continue;
        return {};
      }
      // Darwin's -t appends the archive member in parentheses.
      auto path = Path(line.ends_with(')') ? line.rsplit('(').first.str() : line.str());
      if (!path.string().starts_with(tools.developer.string() + "/"))
        return {};
      auto identity = cache::localIdentity(path);
      if (identity.isNull())
        return {};
      const auto &fields = identity.array();
      if (fields[4].integer() > started.tv_sec ||
          (fields[4].integer() == started.tv_sec && fields[5].integer() >= started.tv_nsec))
        return {};
      inputs.try_emplace(path.string(), std::move(identity));
      system |= path.filename() == "libSystem.tbd" || path.filename() == "libSystem.B.tbd";
    }
    if (system && cache::unchanged(tools.inputs))
      return inputs;
  } catch (const Error &) {
    // Incomplete or changing host input descriptions are ineligible.
  }
  return {};
}

#endif

#ifdef __linux__
bool linuxSystemPath(llvm::StringRef path) {
  return (path.starts_with("/usr/") || path.starts_with("/lib/") ||
          path.starts_with("/lib64/") || path.starts_with("/lib32/") || path == "/lib" ||
          path == "/lib64" || path == "/lib32") &&
         path.find_first_of(" \t\n\r\\$#") == llvm::StringRef::npos;
}

bool pinBefore(Object &inputs, const Path &path, timespec started, bool required = true) {
  auto pin = cache::localIdentity(path);
  if (!pin.isNull()) {
    const auto &fields = pin.array();
    if (fields[4].integer() > started.tv_sec ||
        (fields[4].integer() == started.tv_sec && fields[5].integer() >= started.tv_nsec))
      return false;
  } else if (required) {
    return false;
  }
  inputs.insert_or_assign(path.string(), std::move(pin));
  return true;
}

bool pinSearchPath(Object &inputs, llvm::StringRef paths, timespec started) {
  while (!paths.empty()) {
    auto [path, rest] = paths.split(':');
    if (!linuxSystemPath(path) || !pinBefore(inputs, path.str(), started, false))
      return false;
    paths = rest;
  }
  return true;
}

bool systemELF(const Path &path) {
  std::error_code ec;
  auto canonical = std::filesystem::canonical(path, ec);
  if (ec || !linuxSystemPath(canonical.string()))
    return false;
  struct stat st{};
  if (stat(canonical.c_str(), &st) || st.st_uid != 0 || !S_ISREG(st.st_mode) ||
      (st.st_mode & 022))
    return false;
  auto bytes = llvm::MemoryBuffer::getFile(canonical.string(), false, false);
  if (!bytes)
    return false;
  auto elf = llvm::object::ELFFile<llvm::object::ELF64LE>::create((*bytes)->getBuffer());
  if (!elf) {
    llvm::consumeError(elf.takeError());
    return false;
  }
  auto dynamic = elf->dynamicEntries();
  if (!dynamic) {
    llvm::consumeError(dynamic.takeError());
    return false;
  }
  // Restrict the loader search to built-in locations and the system
  // loader cache. A local RPATH could introduce an unobserved shadow.
  return std::none_of(dynamic->begin(), dynamic->end(), [](const auto &entry) {
    // GNU audit tags are absent from LLVM's dynamic tag table.
    constexpr auto GnuAudit = 0x6ffffefc;
    constexpr auto GnuDependencyAudit = 0x6ffffefb;
    switch (entry.getTag()) {
    case llvm::ELF::DT_RPATH:
    case llvm::ELF::DT_RUNPATH:
    case GnuAudit:
    case GnuDependencyAudit:
    case llvm::ELF::DT_FILTER:
    case llvm::ELF::DT_AUXILIARY:
      return true;
    default:
      return false;
    }
  });
}

bool pinLoaderDirectories(Object &, const Path &, timespec);

bool pinLinuxLoader(Object &inputs, const Workspace &work, const Path &tool, timespec started,
                    const InvocationControl &control, std::set<std::string> &sonames,
                    std::set<std::string> &checked) {
  auto listing = probeTool(work, {"/usr/bin/ldd", tool.string()}, &control, 32768);
  bool loader = false;
  for (llvm::StringRef rows(listing); !rows.empty();) {
    auto [row, rest] = rows.split('\n');
    rows = rest;
    row = row.trim();
    auto [name, selected] = row.split(" => ");
    auto pseudo = name.split(" (").first;
    if (selected.empty() && (pseudo == "linux-vdso.so.1" || pseudo == "linux-gate.so.1"))
      continue;
    auto path = (selected.empty() ? name : selected).split(" (").first;
    if (!linuxSystemPath(path) || !pinBefore(inputs, path.str(), started))
      return false;
    if (checked.insert(path.str()).second &&
        (!systemELF(path.str()) ||
         !pinLoaderDirectories(inputs, Path(path.str()).parent_path(), started)))
      return false;
    if (!selected.empty())
      sonames.insert(name.str());
    loader |=
        selected.empty() && Path(path.str()).filename().string().starts_with("ld-linux");
  }
  return loader;
}

bool pinLoaderDirectories(Object &inputs, const Path &directory, timespec started) {
  if (!pinBefore(inputs, directory, started, false))
    return false;
  // A new glibc-hwcaps directory or its contents can shadow a resolved DSO
  // without rewriting ld.so.cache.
  auto caps = directory / "glibc-hwcaps";
  if (!pinBefore(inputs, caps, started, false))
    return false;
  if (inputs.at(caps.string()).isNull())
    return true;
  std::error_code ec;
  std::filesystem::directory_iterator entries(caps, ec), end;
  while (!ec && entries != end) {
    if (!pinBefore(inputs, entries->path(), started))
      return false;
    entries.increment(ec);
  }
  return !ec;
}

bool pinLoaderCache(Object &inputs, const Workspace &work, timespec started,
                    const InvocationControl &control, const std::set<std::string> &sonames) {
  constexpr auto tool = "/sbin/ldconfig";
  if (!pinBefore(inputs, tool, started))
    return false;
  auto listing = probeTool(work, {tool, "-p"}, &control, 1024 * 1024);
  if (!llvm::StringRef(listing).split('\n').first.contains(" libs found in cache "))
    return false;
  for (llvm::StringRef rows = llvm::StringRef(listing).split('\n').second; !rows.empty();) {
    auto [row, rest] = rows.split('\n');
    rows = rest;
    auto name = row.trim().split(' ').first;
    if (!sonames.contains(name.str()))
      continue;
    auto path = row.split(" => ").second;
    if (!linuxSystemPath(path) || !pinBefore(inputs, path.str(), started, false))
      return false;
  }
  return true;
}

std::optional<HostToolchain> linuxToolchain(const Workspace &work,
                                            const cache::Cache &storage,
                                            llvm::StringRef diagnostics, timespec started,
                                            const InvocationControl &control) try {
  if (!diagnostics.starts_with("Using built-in specs.\n") ||
      diagnostics.contains("\nReading specs from ") ||
      !cache::localIdentity("/etc/ld.so.preload").isNull())
    return {};
  auto line = [&](llvm::StringRef prefix) {
    auto offset = diagnostics.find(prefix);
    return offset == llvm::StringRef::npos
               ? llvm::StringRef{}
               : diagnostics.substr(offset + prefix.size()).split('\n').first;
  };
  auto target = line("\nTarget: ");
  auto compilerPath = line("\nCOMPILER_PATH=");
  auto libraryPath = line("\nLIBRARY_PATH=");
  if ((target != "x86_64-linux-gnu" && target != "aarch64-linux-gnu") ||
      compilerPath.empty() || libraryPath.empty())
    return {};
  Object selected;
  if (!pinBefore(selected, "/usr/bin/cc", started) ||
      !pinBefore(selected, "/etc/ld.so.cache", started) ||
      !pinBefore(selected, "/etc/ld.so.preload", started, false))
    return {};
  auto key =
      "linux-tools-" + hash("graphc.native-cache-linux-toolchain/1",
                            encode(Array{selected, Target::native(4).identity(), target.str(),
                                         compilerPath.str(), libraryPath.str()}))
                           .hex();
  auto observedCompiler = [&](const std::string &cc1) {
    return linuxSystemPath(cc1) && diagnostics.contains("\n " + cc1 + " -E ");
  };
  if (auto hit = storage.get(key);
      hit && !hit->inputs.empty() && observedCompiler(hit->bytes))
    return HostToolchain{{}, {}, {}, {}, std::move(hit->inputs)};

  if (!pinSearchPath(selected, compilerPath, started) ||
      !pinSearchPath(selected, libraryPath, started) ||
      !pinBefore(selected, "/usr/bin", started) || !pinBefore(selected, "/bin", started) ||
      !pinBefore(selected, "/usr/bin/ldd", started))
    return {};
  for (llvm::StringRef directories = compilerPath; !directories.empty();) {
    auto [directory, rest] = directories.split(':');
    directories = rest;
    for (const auto *name : {"real-ld", "collect-ld"}) {
      auto override = Path(directory.str()) / name;
      if (!pinBefore(selected, override, started, false) ||
          !selected.at(override.string()).isNull())
        return {};
    }
  }
  for (const auto *path : {"/usr/bin/real-ld", "/usr/bin/collect-ld"}) {
    if (!pinBefore(selected, path, started, false) || !selected.at(path).isNull())
      return {};
  }
  auto multiarch = target.str();
  for (const Path &directory :
       {Path("/lib"), Path("/lib64"), Path("/usr/lib"), Path("/usr/lib64"),
        Path("/usr/local/lib"), Path("/lib") / multiarch, Path("/usr/lib") / multiarch,
        Path("/usr/local/lib") / multiarch}) {
    if (!pinLoaderDirectories(selected, directory, started))
      return {};
  }
  Path cc = "/usr/bin/cc";
  std::set<std::string> sonames, checked;
  // Run ldd only on identified system ELF binaries. Its report includes
  // transitively loaded shared objects under the same fixed environment.
  if (!systemELF(cc) ||
      !pinLinuxLoader(selected, work, cc, started, control, sonames, checked))
    return {};
  Path cc1, ld;
  for (llvm::StringRef name :
       {"cc1", "as", "ld", "collect2", "lto-wrapper", "liblto_plugin.so"}) {
    const auto query = name.ends_with(".so") ? "-print-file-name=" : "-print-prog-name=";
    auto resolved = probeTool(work, {cc.string(), query + name.str()}, &control);
    Path file = resolved == name && (name == "as" || name == "ld")
                    ? Path("/usr/bin") / name.str()
                    : Path(resolved);
    if (!linuxSystemPath(file.string()) || !systemELF(file) ||
        !pinBefore(selected, file, started) ||
        !pinLoaderDirectories(selected, file.parent_path(), started) ||
        !pinLinuxLoader(selected, work, file, started, control, sonames, checked))
      return {};
    if (name == "cc1")
      cc1 = file;
    if (name == "ld")
      ld = file;
  }
  if (!observedCompiler(cc1.string()) ||
      !probeTool(work, {ld.string(), "--version"}, &control).starts_with("GNU ld ") ||
      probeTool(work, {ld.string(), "--help"}, &control, 128 * 1024)
              .find("--dependency-file") == std::string::npos ||
      !pinLoaderCache(selected, work, started, control, sonames) ||
      !cache::unchanged(selected))
    return {};
  storage.put(key, cc1.string(), selected);
  return HostToolchain{{}, {}, {}, {}, std::move(selected)};
} catch (const Error &error) {
  if (error.code == "cancelled" || error.code == "timeout")
    throw;
  return {};
}

bool stagedLinuxInput(llvm::StringRef path) {
  return path == "driver.o" ||
         (path.starts_with("graphc_fn_") && path.ends_with(".o") && !path.contains('/'));
}

std::optional<Object> linkedLinuxInputs(const Workspace &work, timespec started) try {
  auto deps = readStaged(work, "link-inputs.d", 256 * 1024);
  auto trace = readStaged(work, "link-stdout", 256 * 1024);
  llvm::StringRef rows(deps);
  if (!rows.consume_front("program: \\\n") || !llvm::StringRef(trace).starts_with("GNU ld "))
    return {};
  Object inputs;
  bool libc = false, loader = false, driver = false, complete = false;
  while (!rows.empty()) {
    auto [row, rest] = rows.split('\n');
    rows = rest;
    row = row.trim();
    bool continued = row.consume_back(" \\");
    if (row.empty())
      return {};
    if (stagedLinuxInput(row)) {
      driver |= row == "driver.o";
    } else {
      if (!linuxSystemPath(row) || !pinBefore(inputs, row.str(), started))
        return {};
      auto name = Path(row.str()).filename().string();
      libc |= name == "libc.so.6";
      loader |= name.starts_with("ld-linux");
    }
    if (!continued) {
      complete = true;
      break;
    }
  }
  if (!complete || !libc || !loader || !driver)
    return {};
  // The dependency manifest identifies actual reads. The linker's failed
  // searches and default directories account for a new shadowing input.
  for (llvm::StringRef lines(trace); !lines.empty();) {
    auto [line, rest] = lines.split('\n');
    lines = rest;
    if (line.consume_front("attempt to open ")) {
      auto [path, outcome] = line.rsplit(' ');
      if (outcome != "succeeded" && outcome != "failed")
        return {};
      if (path.starts_with('/')) {
        if (!linuxSystemPath(path) ||
            !pinBefore(inputs, path.str(), started, outcome == "succeeded"))
          return {};
      } else if (!stagedLinuxInput(path) && (outcome == "succeeded" || path.contains('/')))
        return {};
    }
    while (line.consume_front("SEARCH_DIR(\"=")) {
      auto [path, suffix] = line.split("\");");
      if (suffix == line || !linuxSystemPath(path) ||
          !pinBefore(inputs, path.str(), started, false))
        return {};
      line = suffix.ltrim();
    }
    if (line.contains("SEARCH_DIR"))
      return {};
  }
  return inputs;
} catch (const Error &) {
  return {};
}
#endif

struct LocalLink {
  std::optional<cache::Cache> storage;
  std::optional<HostToolchain> toolchain;
  std::optional<Object> linkInputs;
  std::string driverKey, programKey, freshHost;
  NativeExecutable result{};

  bool prepare(const Workspace &work, const NativeCacheRequest &request, NodeID entry,
               size_t memoryBytes, const Array &objects, std::string_view source) {
    auto started = Clock::now();
    llvm::scope_exit account([&] { result.lookupNanos += elapsed(started); });
#ifdef __linux__
    timespec observed{};
    if (!systemELF("/usr/bin/cc") || clock_gettime(CLOCK_REALTIME, &observed))
      return false;
#else
    toolchain = cacheToolchain();
    if (!toolchain)
      return false;
#endif
    storage.emplace(request.database);
    if (!*storage)
      return false;
    try {
      driver(
          work,
          {"/usr/bin/cc", "-std=c11", "-O2", "-g0", "-v", "-E", "driver.c", "-o", "driver.i"},
          false, true, false, "preprocess-", &request.invocation);
    } catch (const Error &error) {
      // The ordinary driver still diagnoses the same source with its normal
      // flags when an unrecognized toolchain rejects the preprocessing probe.
      if (error.code == "link")
        return false;
      throw;
    }
    auto diagnostics = readStaged(work, "preprocess-diagnostics", 128 * 1024);
    auto input = readStaged(work, "driver.i", cache::MaxBinary);
#ifdef __linux__
    toolchain = linuxToolchain(work, *storage, diagnostics, observed, request.invocation);
    constexpr auto driverDomain = "graphc.native-cache-linux-driver/1";
    constexpr auto programDomain = "graphc.native-cache-linux-program/1";
    Array compileProfile{"/usr/bin/cc", "-std=c11",           "-O2",      "-g0",
                         "-c",          "PATH=/usr/bin:/bin", "LC_ALL=C", "TMPDIR=."};
#else
    if (!printedPath(diagnostics, "-isysroot", toolchain->sdk) ||
        diagnostics.find("\n \"" + toolchain->clang.string() + "\" -cc1 ") ==
            std::string::npos)
      return false;
    constexpr auto driverDomain = "graphc.native-cache-driver/1";
    constexpr auto programDomain = "graphc.native-cache-program/1";
#endif
    if (input.empty() || !toolchain || !cache::unchanged(toolchain->inputs))
      return false;
    Array driverInputs{toolchain->inputs, sha256(input).hex()};
#ifdef __linux__
    driverInputs.emplace_back(std::move(compileProfile));
#endif
    driverKey = "driver-" + hash(driverDomain, encode(driverInputs)).hex();
    programKey = "program-" + hash(programDomain,
                                   encode(Array{request.pins.hex(), entry.str(), memoryBytes,
                                                sha256(source).hex(), driverKey, objects}))
                                  .hex();
    if (auto hit = storage->get(programKey);
        hit && !hit->inputs.empty() && cache::unchanged(toolchain->inputs)) {
      result.cached = true;
      result.links = result.hostCompiles = 0;
      linkInputs = std::move(hit->inputs);
      // The record is already digest checked, but must be staged as its own
      // inode before the usual no-overwrite publication step.
      account.release();
      result.lookupNanos += elapsed(started);
      started = Clock::now();
      auto path = work.directory / "program";
      cache::Descriptor file(
          open(path.c_str(), O_WRONLY | O_CLOEXEC | O_CREAT | O_EXCL, 0755));
      if (file.fd < 0 || !cache::writeAll(file.fd, hit->bytes) || file.finish())
        throw Error("file", "cannot create staged executable from local cache");
      result.materializeNanos += elapsed(started);
    }
    return true;
  }

  bool current() const {
    return linkInputs && cache::unchanged(toolchain->inputs) && cache::unchanged(*linkInputs);
  }

  void linkProgram(const Workspace &work, const InvocationControl &control) {
    auto started = Clock::now();
    auto hit = storage->get(driverKey);
    result.lookupNanos += elapsed(started);
    if (hit && cache::unchanged(toolchain->inputs)) {
      work.write("driver.o", hit->bytes);
      result.hostCompiles = 0;
      result.cachedHost = true;
    } else {
      started = Clock::now();
      driver(work,
             {"/usr/bin/cc", "-std=c11", "-O2", "-g0", "-c", "driver.i", "-o", "driver.o"},
             false, true, false, "compile-", &control);
      result.hostCompileNanos = elapsed(started);
      freshHost = readStaged(work, "driver.o", cache::MaxBinary);
    }
    if (!cache::unchanged(toolchain->inputs))
      throw Error("toolchain", "native toolchain changed during cached build");
    timespec beforeLink{};
    bool timed = !clock_gettime(CLOCK_REALTIME, &beforeLink);
    started = Clock::now();
#ifdef __linux__
    driver(work,
           {"/usr/bin/cc", "-std=c11", "-O2", "-g0", "-v",
            "-Wl,--verbose,--dependency-file=link-inputs.d", "driver.o", "@units.rsp", "-o",
            "program"},
           false, true, true, "link-", &control);
#else
    driver(work,
           {"/usr/bin/cc", "-std=c11", "-O2", "-g0", "-v", "-Wl,-t", "driver.o", "@units.rsp",
            "-o", "program"},
           false, true, true, "link-", &control);
#endif
    result.linkNanos = elapsed(started);
    if (!cache::unchanged(toolchain->inputs))
      throw Error("toolchain", "native toolchain changed during cached build");
    if (timed)
#ifdef __linux__
      linkInputs = linkedLinuxInputs(work, beforeLink);
#else
      linkInputs = linkedInputs(work, *toolchain, beforeLink);
#endif
  }
};
} // namespace

static NativeExecutable linkProgram(const Snapshot &snapshot, NodeID entry,
                                    std::span<const CompiledUnit> units,
                                    const Path &destination, size_t memoryBytes, bool service,
                                    const host::NativePlan *plan, Object *receipt,
                                    const NativeCacheRequest *request = nullptr) {
  if (request)
    request->invocation.check();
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
  LocalLink local;
  const auto *control = request ? &request->invocation : nullptr;
  auto eligible = request && tasks.isNull() && !service && !plan && !receipt;
  Array objects, adapters;
  for (const auto &unit : units) {
    if (unit.object.empty() || unit.object.size() != unit.size ||
        hash("blob", unit.object) != unit.digest)
      throw Error("object", "missing or invalid object bytes", unit.id.str());
    host::requireNative(unit.object, unit.id);
    if (receipt || eligible)
      objects.emplace_back(
          Object{{"id", unit.id.str()}, {"digest", unit.digest.hex()}, {"bytes", unit.size}});
  }
  auto prepared =
      eligible && local.prepare(work, *request, entry, memoryBytes, objects, source);
  if (local.result.cached && !local.current()) {
    if (unlink((work.directory / "program").c_str()))
      throw Error("file", "cannot discard stale staged executable");
    prepared = false;
    local.result.cached = false;
    local.result.links = local.result.hostCompiles = 1;
  }
  if (!local.result.cached) {
    std::string list;
    for (const auto &unit : units) {
      auto filename = symbol(unit.id) + ".o";
      work.write(filename, unit.object);
      list += filename + "\n";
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
    if (prepared)
      local.linkProgram(work, *control);
    else {
      auto started = Clock::now();
      link(work, service, plan, receipt, control);
      local.result.linkNanos = elapsed(started);
    }
  }
  auto materialize = Clock::now();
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
  // Freeze candidate bytes before publishing a writable alias to the staged
  // inode. An exporter can never alter an entry through its output.
  std::string cacheBytes;
  if (prepared && !local.result.cached && local.linkInputs &&
      (*file)->getBufferSize() <= cache::MaxBinary)
    cacheBytes = (*file)->getBuffer().str();
  if (control)
    control->check();
  if (local.result.cached && !local.current())
    throw Error("toolchain", "native toolchain changed before executable publication");
  std::error_code ec;
  std::filesystem::create_hard_link(program, output, ec);
  if (ec)
    throw Error("file", "cannot publish new executable: " + ec.message());
  local.result.materializeNanos += elapsed(materialize);
  local.result.digest = digest;
  local.result.bytes = (*file)->getBufferSize();
  if (prepared && !local.result.cached && cache::unchanged(local.toolchain->inputs)) {
    if (!local.freshHost.empty())
      local.storage->put(local.driverKey, local.freshHost, {});
    if (!cacheBytes.empty() && cache::unchanged(*local.linkInputs))
      local.storage->put(local.programKey, cacheBytes, *local.linkInputs);
  }
  return local.result;
}

void NativeExecutable::describe(Object &result) const {
  result["link_executions"] = links;
  result["host_compile_executions"] = hostCompiles;
  result["native_cache_hit"] = cached;
  result["host_object_cache_hit"] = cachedHost;
  result["native_build_ns"] = Object{{"lookup", lookupNanos},
                                     {"host_compile", hostCompileNanos},
                                     {"link", linkNanos},
                                     {"materialize", materializeNanos}};
}

NativeExecutable linkCachedExecutable(const Snapshot &snapshot, NodeID entry,
                                      std::span<const CompiledUnit> units,
                                      const Path &destination, size_t memoryBytes,
                                      const NativeCacheRequest &request) {
  return linkProgram(snapshot, entry, units, destination, memoryBytes, false, nullptr,
                     nullptr, &request);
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
