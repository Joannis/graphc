#include "graphc/Runtime/Runner.h"
#include "../Semantics/Sites.h"
#include "HostObject.h"
#include "Reply.h"
#include "graphc/Runtime/Protocol.h"
#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <llvm/Support/FileSystem.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <libproc.h>
#include <sys/resource.h>
#endif

namespace graphc {
namespace {
using namespace std::chrono;
using Clock = steady_clock;
using namespace protocol;

void check(int rc) {
  if (rc)
    throw Error("worker", std::strerror(rc));
}

struct Sockets {
  int fds[2]{-1, -1};
  Sockets() {
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) < 0)
      check(errno);
  }
  Sockets(const Sockets &) = delete;
  void closeChild() {
    if (fds[1] != -1)
      close(std::exchange(fds[1], -1));
  }
  ~Sockets() {
    closeChild();
    close(fds[0]);
  }
};

struct Actions {
  posix_spawn_file_actions_t actions;
  Actions() { check(posix_spawn_file_actions_init(&actions)); }
  ~Actions() { posix_spawn_file_actions_destroy(&actions); }
};
struct Attributes {
  posix_spawnattr_t attr;
  Attributes() { check(posix_spawnattr_init(&attr)); }
  ~Attributes() { posix_spawnattr_destroy(&attr); }
};

struct Child {
  pid_t pid = -1;
  Child() = default;
  Child(const Child &) = delete;
  ~Child() {
    if (pid > 0) {
      kill(pid, SIGKILL);
      while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
      }
    }
  }
  void reap(Clock::time_point deadline) {
    int status = 0;
    while (true) {
      auto result = waitpid(pid, &status, WNOHANG);
      if (result > 0)
        break;
      if (result < 0 && errno != EINTR) {
        pid = -1;
        check(errno);
      }
      if (Clock::now() >= deadline)
        throw Error("timeout", "execution worker failed to exit before its deadline");
      poll(nullptr, 0, 1);
    }
    pid = -1;
    if (WIFSIGNALED(status))
      throw Error(WTERMSIG(status) == SIGXCPU ? "timeout" : "worker_signal",
                  "execution worker received signal " + std::to_string(WTERMSIG(status)));
    if (!WIFEXITED(status) || WEXITSTATUS(status))
      throw Error("worker", "execution worker failed");
  }
};

void waitFor(int fd, short events, Clock::time_point deadline, [[maybe_unused]] pid_t pid) {
  pollfd pfd{fd, events, 0};
  while (true) {
    auto remaining = ceil<milliseconds>(deadline - Clock::now()).count();
    if (remaining <= 0)
      throw Error("timeout", "execution worker exceeded wall-clock limit");
#ifdef __APPLE__
    // Darwin does not enforce RLIMIT_DATA. Sample the physical footprint in
    // the supervisor, including time spent loading and linking objects.
    rusage_info_v0 usage{};
    if (proc_pid_rusage(pid, RUSAGE_INFO_V0, reinterpret_cast<rusage_info_t *>(&usage)) ==
        0) {
      if (usage.ri_phys_footprint > 512ULL * 1024 * 1024)
        throw Error("memory", "execution worker exceeded footprint limit");
    } else if (errno != ESRCH) {
      throw Error("isolation", "cannot inspect execution worker footprint");
    }
    remaining = std::min<decltype(remaining)>(remaining, 10);
#endif
    int rc = poll(&pfd, 1, static_cast<int>(remaining));
    if (rc > 0)
      return;
    if (rc < 0 && errno != EINTR)
      check(errno);
  }
}

Array invoke(const Runner &runner, std::string_view input, size_t count, size_t width,
             std::vector<std::string> *outputs) {
  if (!runner.binary.is_absolute() || runner.timeout.count() < 1 ||
      runner.timeout > minutes(1))
    throw Error("worker", "expected an absolute worker path and a timeout of 1..60000 ms");
  Sockets sockets;
  int fd = sockets.fds[0];
  if (fcntl(fd, F_SETFL, O_NONBLOCK) < 0)
    check(errno);
  Attributes attrs;
  Actions actions;
  check(posix_spawn_file_actions_adddup2(&actions.actions, sockets.fds[1], STDIN_FILENO));
  check(posix_spawn_file_actions_adddup2(&actions.actions, sockets.fds[1], STDOUT_FILENO));
  check(posix_spawn_file_actions_addopen(&actions.actions, STDERR_FILENO, "/dev/null",
                                         O_WRONLY, 0));
#ifdef __APPLE__
  int one = 1;
  if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)) < 0)
    check(errno);
  constexpr int SendFlags = 0;
  check(posix_spawnattr_setflags(&attrs.attr, POSIX_SPAWN_CLOEXEC_DEFAULT));
#else
  constexpr int SendFlags = MSG_NOSIGNAL;
  check(posix_spawn_file_actions_addclosefrom_np(&actions.actions, 3));
#endif
  Child child;
  auto path = runner.binary.string();
  char *args[] = {path.data(), nullptr};
  char *environment[] = {nullptr};
  auto deadline = Clock::now() + runner.timeout;
  pid_t pid;
  check(posix_spawn(&pid, path.c_str(), &actions.actions, &attrs.attr, args, environment));
  child.pid = pid;
  sockets.closeChild();
  while (!input.empty()) {
    waitFor(fd, POLLOUT, deadline, pid);
    ssize_t n = send(fd, input.data(), input.size(), SendFlags);
    if (n > 0)
      input.remove_prefix(static_cast<size_t>(n));
    else if (n < 0 && errno != EINTR && errno != EAGAIN)
      check(errno);
  }
  shutdown(fd, SHUT_WR);
  std::string response;
  while (true) {
    waitFor(fd, POLLIN, deadline, pid);
    char buffer[4096];
    ssize_t n = recv(fd, buffer, sizeof(buffer), 0);
    if (n == 0)
      break;
    if (n < 0) {
      if (errno == EINTR || errno == EAGAIN)
        continue;
      check(errno);
    }
    response.append(buffer, static_cast<size_t>(n));
    if (response.size() > MaxResponse + (outputs ? MaxOutputBytes : 0))
      throw Error("worker", "oversized worker response");
  }
  child.reap(deadline);
  return parseReply(response, GRAPHC_WORKER_VERSION, count, width, outputs);
}

template <class Read, class Compile>
Array executeClosure(const Runner &runner, NodeID subject, const Signature &sig,
                     std::span<const Array> cases, const Input *input,
                     std::vector<std::string> *outputs, Read read, Compile compile) {
  if (cases.empty() || cases.size() > MaxCases)
    throw Error("limit", "worker requires 1..256 cases", subject.str());
  if (sig.effects.output && !outputs)
    throw Error("effects", "missing output capture", subject.str());
  if (sig.effects.input != (input != nullptr))
    throw Error("effects",
                sig.effects.input
                    ? "missing input snapshot"
                    : "unexpected input for a function without the input effect",
                subject.str());
  Array inputs;
  for (const auto &args : cases) {
    sig.validate(args);
    auto flat = sig.flatten(args);
    inputs.emplace_back(Array(flat.begin(), flat.end()));
  }
  std::vector<NodeID> work{subject};
  std::set<NodeID> visited{subject};
  Array sizes;
  std::string objects;
  for (size_t i = 0; i < work.size(); ++i) {
    auto id = work[i];
    auto bytes = compile(id);
    if (bytes.empty() || bytes.size() > MaxInput - objects.size() || work.size() > MaxUnits)
      throw Error("limit", "program exceeds worker limits", subject.str());
    host::requireNative(bytes, id);
    sizes.emplace_back(bytes.size());
    objects += bytes;
    for (auto edge : read(id).dependencies)
      if (edge.kind == DependencyKind::Implementation && visited.insert(edge.target).second)
        work.push_back(edge.target);
  }
  auto header = encode(Object{{"version", Version},
                              {"worker", GRAPHC_WORKER_VERSION},
                              {"entry", subject.str()},
                              {"framed", sig.framed()},
                              {"writes", sig.effects.output},
                              {"data", input ? Value(input->bytes().size()) : Value{}},
                              {"inputs", sig.inputWidth()},
                              {"outputs", sig.result.width()},
                              {"cases", std::move(inputs)},
                              {"sizes", std::move(sizes)}});
  if (header.size() > MaxHeader)
    throw Error("limit", "worker header too large", subject.str());
  std::string packet;
  for (int shift : {24, 16, 8, 0})
    packet.push_back(static_cast<char>((header.size() >> shift) & 255));
  packet += header;
  if (input)
    packet += input->bytes();
  packet += objects;
  Array results;
  std::vector<std::string> captured;
  try {
    results = invoke(runner, packet, cases.size(), sig.result.width(),
                     sig.effects.output ? &captured : nullptr);
  } catch (GuardFailure &failure) {
    auto origin = NodeID::parse(failure.node);
    if (!visited.contains(origin))
      throw Error("worker", "guard refers to a function outside the linked program");
    if (failure.site) {
      try {
        failure.location =
            detail::sourceLocation("body", read(origin).payload.at("body"), failure.site);
      } catch (const Error &) {
        throw Error("worker", "guard refers to an invalid expression", failure.node);
      }
    }
    throw;
  }
  for (auto &value : results) {
    std::vector<int64_t> slots;
    for (const auto &word : value.array())
      slots.push_back(word.integer());
    try {
      value = sig.result.expand(slots);
    } catch (const Error &e) {
      throw Error("worker", e.what(), subject.str());
    }
  }
  if (outputs)
    *outputs = std::move(captured);
  return results;
}
} // namespace

Runner Runner::sibling(const char *argv0) {
  static int anchor;
  auto exe = std::filesystem::path(llvm::sys::fs::getMainExecutable(argv0, &anchor));
  return {exe.parent_path() / "graph-runner"};
}

std::string_view Runner::isolation() {
#ifdef GRAPHC_SECCOMP
  return "linux_seccomp";
#else
  return "process";
#endif
}

Value Runner::identity() const {
  return Object{{"worker", protocol::Version},
                {"implementation", GRAPHC_WORKER_VERSION},
                {"isolation", isolation()},
                {"max_cases", protocol::MaxCases},
                {"max_data", MaxInputBytes},
                {"max_output", MaxOutputBytes},
#ifdef GRAPHC_SANITIZED
                {"sanitized", true},
#else
                {"sanitized", false},
#endif
                {"timeout_ms", timeout.count()},
                {"depth", MaxCallDepth},
                {"max_input", protocol::MaxInput}};
}

Value Runner::execute(Engine &e, NodeID id, const Array &args, std::string *entryObject,
                      const Input *input, std::string *output,
                      const ObjectPins *verified) const {
  std::vector<std::string> bytes;
  auto results = executeMany(e, id, std::span(&args, 1), entryObject, input,
                             output ? &bytes : nullptr, verified);
  if (output)
    *output = bytes.empty() ? std::string{} : std::move(bytes.front());
  return std::move(results.front());
}
Value Runner::execute(Context &ctx, NodeID id, const Array &args, const Input *input,
                      std::string *output) const {
  std::vector<std::string> bytes;
  auto results = executeMany(ctx, id, std::span(&args, 1), input, output ? &bytes : nullptr);
  if (output)
    *output = bytes.empty() ? std::string{} : std::move(bytes.front());
  return std::move(results.front());
}
Array Runner::executeMany(Engine &e, NodeID id, std::span<const Array> cases,
                          std::string *entryObject, const Input *input,
                          std::vector<std::string> *outputs,
                          const ObjectPins *verified) const {
  return executeClosure(
      *this, id, readSignature(e.view(), id), cases, input, outputs,
      [&](NodeID n) -> const Node & { return e.view().at(n); },
      [&](NodeID n) {
        auto object = e.run("compile", n);
        if (verified) {
          auto pin = verified->find(n);
          if (pin == verified->end() || pin->second != object.output)
            throw Error("nonreproducible", "worker object differs from release evidence",
                        n.str());
        }
        if (entryObject && id == n)
          *entryObject = object.bytes;
        return std::move(object.bytes);
      });
}
Array Runner::executeMany(Context &ctx, NodeID id, std::span<const Array> cases,
                          const Input *input, std::vector<std::string> *outputs) const {
  return executeClosure(
      *this, id, readSignature(ctx, id), cases, input, outputs,
      [&](NodeID n) { return ctx.read(n); },
      [&](NodeID n) { return ctx.query("compile", n); });
}
} // namespace graphc
