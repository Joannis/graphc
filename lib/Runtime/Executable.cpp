#include "graphc/Runtime/Executable.h"
#include "HostObject.h"
#include "Hosts.h"
#include "graphc/Semantics/Module.h"
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <llvm/Support/MemoryBuffer.h>
#include <poll.h>
#include <spawn.h>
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

struct Actions {
  posix_spawn_file_actions_t files;
  Actions() { check(posix_spawn_file_actions_init(&files)); }
  ~Actions() { posix_spawn_file_actions_destroy(&files); }
};
struct Attributes {
  posix_spawnattr_t options;
  Attributes() { check(posix_spawnattr_init(&options)); }
  ~Attributes() { posix_spawnattr_destroy(&options); }
};

// Run a fixed host tool with a private working directory. Every argument and
// every filename in the response file is generated here. No shell is involved.
void link(const Workspace &work) {
  Actions actions;
  Attributes attributes;
  auto *files = &actions.files;
  auto *options = &attributes.options;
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
  check(posix_spawn_file_actions_addopen(files, STDOUT_FILENO, "/dev/null", O_WRONLY, 0));
  check(posix_spawn_file_actions_addopen(files, STDERR_FILENO, "diagnostics",
                                         O_WRONLY | O_CREAT | O_EXCL, 0600));
  std::vector<std::string> arguments{"/usr/bin/cc", "-std=c11",   "-O2", "-g0",
                                     "driver.c",    "@units.rsp", "-o",  "program"};
#ifdef __APPLE__
  arguments.emplace_back("-mmacosx-version-min=14.0");
#endif
  std::vector<char *> argv;
  for (auto &arg : arguments)
    argv.push_back(arg.data());
  argv.push_back(nullptr);
  char path[] = "PATH=/usr/bin:/bin", locale[] = "LC_ALL=C", temporary[] = "TMPDIR=.";
  char *env[] = {path, locale, temporary, nullptr};
  pid_t child;
  check(posix_spawn(&child, argv.front(), files, options, argv.data(), env));
  using namespace std::chrono;
  auto deadline = steady_clock::now() + seconds(120);
  int status = 0;
  while (true) {
    auto result = waitpid(child, &status, WNOHANG);
    if (result > 0)
      break;
    if (result < 0 && errno != EINTR)
      check(errno);
    if (steady_clock::now() >= deadline) {
      kill(-child, SIGKILL);
      while (waitpid(child, nullptr, 0) < 0 && errno == EINTR) {
      }
      throw Error("link_timeout", "host C driver did not exit in 120 seconds");
    }
    poll(nullptr, 0, 5);
  }
  if (!WIFEXITED(status) || WEXITSTATUS(status))
    throw Error("link", work.diagnostics());
}

Signature signature(const Snapshot &snapshot, NodeID id) {
  auto &node = snapshot.at(id);
  if (node.kind != NodeKind::Function)
    throw Error("type", "entry must be a function", id.str());
  return Signature::fromPayload(node.payload);
}

} // namespace

NodeID selectEntry(const Snapshot &snapshot, std::optional<NodeID> root,
                   std::optional<std::string_view> requested) {
  if (root && requested)
    throw Error("usage", "choose one of --root UUID or --entry NAME");
  if (root) {
    (void)signature(snapshot, *root);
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

NativeExecutable linkExecutable(const Snapshot &snapshot, NodeID entry,
                                std::span<const CompiledUnit> units,
                                const Path &destination) {
  if (destination.empty() || destination.string().find('\0') != std::string::npos)
    throw Error("file", "invalid executable destination");
  auto output = std::filesystem::absolute(destination);
  if (std::filesystem::symlink_status(output).type() != std::filesystem::file_type::not_found)
    throw Error("file", "output path already exists");
  Workspace work(output.parent_path());
  work.write("driver.c", host::adapter(entry, signature(snapshot, entry)));
  std::string list;
  for (auto &unit : units) {
    if (unit.object.empty() || unit.object.size() != unit.size ||
        hash("blob", unit.object) != unit.digest)
      throw Error("object", "missing or invalid object bytes", unit.id.str());
    host::requireNative(unit.object, unit.id);
    auto filename = symbol(unit.id) + ".o";
    work.write(filename, unit.object);
    list += filename + "\n";
  }
  work.write("units.rsp", list);
  link(work);
  auto program = work.directory / "program";
  auto file = llvm::MemoryBuffer::getFile(program.string(), false, false);
  if (!file)
    throw Error("file", "cannot read linked executable");
  auto digest = hash("executable", (*file)->getBuffer());
  std::error_code ec;
  std::filesystem::create_hard_link(program, output, ec);
  if (ec)
    throw Error("file", "cannot publish new executable: " + ec.message());
  return {digest, (*file)->getBufferSize()};
}

} // namespace graphc
