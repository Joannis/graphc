#include "Process.h"
#include "graphc/Runtime/Protocol.h"
#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <libproc.h>
#include <sys/resource.h>
#endif

namespace graphc::detail {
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

void checkCancellation(const std::atomic<bool> *cancel) {
  if (cancel && cancel->load())
    throw Error("cancelled", "worker invocation cancelled");
}

struct Child {
  pid_t pid = -1;
  bool group = false, tasks = false;
  Child() = default;
  Child(const Child &) = delete;
  ~Child() {
    if (pid > 0) {
      if (tasks) {
        // Allow the coordinator to reap its children on an outer timeout.
        // Fall back to killing the entire private group if it stops responding.
        kill(pid, SIGTERM);
        for (int attempt = 0; attempt < 50; ++attempt) {
          siginfo_t info{};
          if (waitid(P_PID, pid, &info, WEXITED | WNOHANG | WNOWAIT) == 0 &&
              info.si_pid == pid)
            break;
          poll(nullptr, 0, 1);
        }
      }
      kill(group ? -pid : pid, SIGKILL);
      while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
      }
    }
  }
  void reap(Clock::time_point deadline, const std::atomic<bool> *cancel) {
    int status = 0;
    while (true) {
      checkCancellation(cancel);
      if (group) {
        // Keep the leader waitable until cleanup, so the process group ID
        // cannot be reused between observing exit and killing descendants.
        siginfo_t info{};
        if (waitid(P_PID, pid, &info, WEXITED | WNOHANG | WNOWAIT) < 0) {
          if (errno == EINTR)
            continue;
          check(errno);
        }
        if (info.si_pid == pid) {
          kill(-pid, SIGKILL);
          group = false;
        } else {
          if (Clock::now() >= deadline)
            throw Error("timeout", "child group failed to exit before its deadline");
          poll(nullptr, 0, 1);
          continue;
        }
      }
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

void waitFor(int fd, short events, Clock::time_point deadline, [[maybe_unused]] pid_t pid,
             const std::atomic<bool> *cancel) {
  pollfd pfd{fd, events, 0};
  while (true) {
    checkCancellation(cancel);
    auto remaining = ceil<milliseconds>(deadline - Clock::now()).count();
    if (cancel)
      remaining = std::min<decltype(remaining)>(remaining, 5);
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

} // namespace

std::string supervise(ProcessKind kind, std::vector<std::string> command,
                      std::span<const std::string_view> input, Deadline deadline,
                      size_t limit, const OnCall &onCall, const std::atomic<bool> *cancel) {
  checkCancellation(cancel);
  if (command.empty() || !command.front().starts_with('/') ||
      (kind != ProcessKind::Worker && onCall))
    throw Error("worker", "invalid child configuration");
  if (Clock::now() >= deadline)
    throw Error("timeout", "expired execution deadline");
  Sockets sockets;
  int fd = sockets.fds[0];
  if (fcntl(fd, F_SETFL, O_NONBLOCK) < 0)
    check(errno);
  Attributes attrs;
  Actions actions;
  Child child;
  child.group = kind != ProcessKind::Worker;
  child.tasks = kind == ProcessKind::TaskWorker;
  short flags = 0;
  if (child.group) {
    flags |= POSIX_SPAWN_SETPGROUP;
    check(posix_spawnattr_setpgroup(&attrs.attr, 0));
  }
  check(posix_spawn_file_actions_adddup2(&actions.actions, sockets.fds[1], STDIN_FILENO));
  check(posix_spawn_file_actions_adddup2(&actions.actions, sockets.fds[1], STDOUT_FILENO));
  check(posix_spawn_file_actions_addopen(&actions.actions, STDERR_FILENO, "/dev/null",
                                         O_WRONLY, 0));
#ifdef __APPLE__
  int one = 1;
  if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)) < 0)
    check(errno);
  constexpr int SendFlags = 0;
  flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#else
  constexpr int SendFlags = MSG_NOSIGNAL;
  check(posix_spawn_file_actions_addclosefrom_np(&actions.actions, 3));
#endif
  check(posix_spawnattr_setflags(&attrs.attr, flags));
  std::vector<char *> args;
  for (auto &arg : command)
    args.push_back(arg.data());
  args.push_back(nullptr);
  char *environment[] = {nullptr};
  pid_t pid;
  check(posix_spawn(&pid, args.front(), &actions.actions, &attrs.attr, args.data(),
                    environment));
  child.pid = pid;
  sockets.closeChild();
  auto sendAll = [&](std::string_view bytes) {
    while (!bytes.empty()) {
      waitFor(fd, POLLOUT, deadline, pid, cancel);
      ssize_t n = send(fd, bytes.data(), bytes.size(), SendFlags);
      if (n > 0)
        bytes.remove_prefix(static_cast<size_t>(n));
      else if (n < 0 && errno != EINTR && errno != EAGAIN)
        check(errno);
    }
  };
  for (auto part : input)
    sendAll(part);
  if (!onCall)
    shutdown(fd, SHUT_WR);
  std::string response;
  while (true) {
    waitFor(fd, POLLIN, deadline, pid, cancel);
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
    if (response.size() > limit)
      throw Error(kind == ProcessKind::Provider ? "capability_response" : "worker",
                  "oversized child response");
    if (onCall && (response.starts_with(CallMagic) || response.starts_with(StreamMagic) ||
                   response.starts_with(ProfileMagic))) {
      if (auto result = onCall(response)) {
        sendAll(*result);
        response.clear();
      }
    }
  }
  if ((response.starts_with(CallMagic) || response.starts_with(StreamMagic) ||
       response.starts_with(ProfileMagic)) &&
      kind == ProcessKind::Worker)
    throw Error("worker", "unexpected or truncated worker call");
  child.reap(deadline, cancel);
  return response;
}
} // namespace graphc::detail
