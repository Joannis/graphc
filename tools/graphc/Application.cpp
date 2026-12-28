#include "Application.h"
#include "../../lib/Runtime/HostProcess.h"
#include "../Project.h"
#include "Build.h"
#include <atomic>
#include <cerrno>
#include <csignal>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

namespace graphc {
namespace {
namespace fs = std::filesystem;
[[noreturn]] void usage() {
  throw Error("usage", "invalid application options, see graphc COMMAND --help");
}

// Work on the child only in the supervising thread. A handler can run
// between waitpid and invalidation of the pid or interrupt another syscall.
static_assert(std::atomic<int>::is_always_lock_free);
std::atomic<int> pendingSignal = 0;
void forward(int signal) { pendingSignal.store(signal); }

struct Relay {
  struct sigaction term{}, interrupt{};
  bool hasTerm = false, hasInt = false;

  bool install() {
    struct sigaction action{};
    action.sa_handler = forward;
    if (sigemptyset(&action.sa_mask) || sigaction(SIGTERM, &action, &term))
      return false;
    hasTerm = true;
    hasInt = sigaction(SIGINT, &action, &interrupt) == 0;
    return hasInt;
  }
  bool restore() noexcept {
    bool first = !std::exchange(hasInt, false) || !sigaction(SIGINT, &interrupt, nullptr);
    bool second = !std::exchange(hasTerm, false) || !sigaction(SIGTERM, &term, nullptr);
    return first && second;
  }
  ~Relay() { (void)restore(); }
};

// Keep the driver outside the executable. No shell, graph-supplied argv,
// inherited project locks or extra protocol wrapper around the child's I/O.
int launch(std::string path, std::vector<char *> args) {
  args.insert(args.begin(), path.data());
  args.push_back(nullptr);
  detail::posix::Spawn setup;
  if (setup.init())
    throw Error("process", "cannot create launch actions or attributes");
  auto &actions = setup.files;
  auto &attr = setup.attributes;
#if defined(__APPLE__)
  if (posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT))
    throw Error("process", "cannot isolate child descriptors");
  for (int fd = 0; fd < 3; ++fd)
    if (posix_spawn_file_actions_addinherit_np(&actions, fd))
      throw Error("process", "cannot inherit standard streams");
#elif defined(__GLIBC__) && defined(__GLIBC_PREREQ)
#if __GLIBC_PREREQ(2, 34)
  if (posix_spawn_file_actions_addclosefrom_np(&actions, 3))
    throw Error("process", "cannot isolate child descriptors");
#endif
#endif
  Relay relay;
  if (!relay.install())
    throw Error("process", "cannot install application signal handlers");
  pid_t pid;
  if (posix_spawn(&pid, path.c_str(), &actions, &attr, args.data(), environ))
    throw Error("process", "cannot launch the linked application");
  detail::posix::Child child(pid);
  if (setup.finish())
    throw Error("process", "cannot release application spawn settings");
  int status = 0;
  while (child.pid > 0) {
    int rc = child.pollExit(status);
    if (rc && rc != EINTR)
      throw Error("process", "cannot reap application");
    if (child.pid <= 0)
      break;
    if (int signal = pendingSignal.exchange(0))
      if (::kill(child.pid, signal) && errno != ESRCH)
        throw Error("process", "cannot forward application signal");
    if (detail::posix::delay(10))
      throw Error("process", "cannot wait for application");
  }
  if (!relay.restore())
    throw Error("process", "cannot restore application signal handlers");
  if (WIFEXITED(status))
    return WEXITSTATUS(status);
  return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 1;
}
} // namespace

bool applicationCommand(int argc, char **argv) {
  if (argc < 2)
    return false;
  std::string_view op(argv[1]);
  if (op == "init") {
    for (int i = 2; i < argc; ++i)
      if (std::string_view(argv[i]) == "--template")
        return true;
    return false;
  }
  if (op == "build" || op == "run") {
    if (argc > 2 && argv[2][0] != '-')
      return false;
    // Keep the existing project-store build shortcut.
    if (op == "build")
      for (int i = 2; i < argc; ++i)
        if (std::string_view(argv[i]) == "--exe" || std::string_view(argv[i]) == "--service")
          return false;
    return true;
  }
  return op == "add" || op == "install" || op == "test" || op == "obligations";
}

Value runApplication(int argc, char **argv, std::optional<int> &childStatus) try {
  std::string op = argv[1];
  ProjectOptions project;
  Object args, packages;
  std::vector<char *> common{argv[0]}, trailing;
  std::vector<std::string> includes;
  Array libraries;
  fs::path approvals, links, adapterPolicy;
  bool init = op == "init", run = op == "run", live = false, preview = false, input = false;
  auto put = [&](std::string key, Value value) {
    if (!args.emplace(std::move(key), std::move(value)).second)
      usage();
  };
  for (int i = 2; i < argc; ++i) {
    std::string_view flag(argv[i]);
    auto next = [&]() {
      if (++i == argc)
        usage();
      return pathArgument(argv[i]);
    };
    if (flag == "--project" && project.project.empty())
      project.project = next();
    else if (flag == "--template" && init)
      put("template", next());
    else if ((flag == "--wasm" || flag == "--webgpu") && op == "build")
      put(flag == "--wasm" ? "wasm" : "webgpu", true);
    else if (flag == "--checked" && init)
      put("checked", true);
    else if (flag == "--name" && init)
      put("name", next());
    else if (flag == "--preview" && !preview &&
             (op == "add" || op == "install" || op == "build"))
      preview = true;
    else if (flag == "--locked" && !init && op != "add")
      put("locked", true);
    else if (flag == "--reproducible" && op == "build")
      put("reproducible", true);
    else if (flag == "--verify-build" && op == "build")
      put("verify_build", optionDocument(next(), "build_receipt"));
    else if (flag == "--include-lock")
      put("include_lock", true);
    else if (flag == "--verbose")
      put("verbose", true);
    else if (flag == "--if-review")
      put("if_review", Digest::parse(next()).hex());
    else if (flag == "--replay" && run)
      put("replay", optionDocument(next(), "replay"));
    else if (flag == "--stdin" && run && !input)
      input = true;
    else if (flag == "--standalone" && run && !live)
      live = true;
    else if (flag == "--adapter-policy" && adapterPolicy.empty())
      adapterPolicy = next();
    else if (flag == "--adapters" && approvals.empty())
      approvals = next();
    else if (flag == "--native" && links.empty())
      links = next();
    else if (flag == "--include" || flag == "--library-dir") {
      auto dir = fs::canonical(next());
      if (!fs::is_directory(dir))
        throw Error("adapter", "expected an operator-selected directory");
      if (flag == "--include" && includes.size() < 8)
        includes.push_back(dir.string());
      else if (flag == "--library-dir" && libraries.size() < 8)
        libraries.emplace_back(dir.string());
      else
        usage();
    } else if (flag == "--" && run) {
      trailing.assign(argv + i + 1, argv + argc);
      break;
    } else if (init && !flag.starts_with("-") && project.project.empty())
      project.project = pathArgument(argv[i]);
    else if (op == "add" && !flag.starts_with("-")) {
      auto at = flag.find('@');
      if (!packages
               .emplace(std::string(flag.substr(0, at)),
                        at == flag.npos ? "*" : flag.substr(at + 1))
               .second)
        throw Error("usage", "repeated dependency");
    } else
      collectOption(common, i, argc, argv);
  }
  if (op == "add") {
    if (packages.empty())
      usage();
    put("packages", std::move(packages));
    if (preview)
      put("preview", true);
  } else if (preview)
    op = "preview";
  if ((args.contains("reproducible") || args.contains("verify_build")) &&
      (op != "build" || args.contains("wasm") || args.contains("webgpu")))
    throw Error("build_receipt", "reproduction requires a native source application build");
  if (!approvals.empty() && !links.empty())
    usage();
  if (approvals.empty() && (!includes.empty() || !libraries.empty()))
    usage();
  bool native = !approvals.empty() || !links.empty();
  if ((args.contains("wasm") || args.contains("webgpu")) && native)
    usage();
  if (native && op != "build" && !run)
    usage();
  if (run) {
    live |= native || (!trailing.empty() && std::string_view(trailing.front()) == "--listen");
    if (live) {
      if (input || args.contains("replay"))
        usage();
      op = "build";
    } else if (!trailing.empty()) {
      Array values;
      for (auto *arg : trailing)
        values.emplace_back(parseJSON(arg));
      put("args", std::move(values));
    }
  }
  auto options = launchOptions(static_cast<int>(common.size()), common.data(), 1, nullptr,
                               nullptr, false, true);
  options.access = Access::Specification;
  if (init) {
    if (project.project.empty())
      project.project = fs::current_path();
    fs::create_directories(project.project);
  }
  auto located = Project::discover(project);
  located.configure(options, project);
  auto &host = *options.application;
  host.directAdd = true;
  if (!adapterPolicy.empty()) {
    if ((!native && op != "preview") || args.contains("wasm") || args.contains("webgpu"))
      usage();
    host.adapterPolicy = optionDocument(adapterPolicy.c_str(), "adapter_policy");
  }
  if (!links.empty())
    host.links = optionDocument(links.c_str(), "native_links");
  if (!approvals.empty())
    approveAdapters(host, approvals, std::move(includes), std::move(libraries));
  if (input)
    put("input", readInput().value());
  auto result = [&] {
    Store scratch(":memory:");
    return Session(scratch, std::move(options)).call("graph.app_" + op, args);
  }();
  if (live && result.at("ok").boolean())
    childStatus = launch(result.at("binary").string(), std::move(trailing));
  return result;
} catch (const std::filesystem::filesystem_error &e) {
  throw Error("application", e.what());
}
} // namespace graphc
