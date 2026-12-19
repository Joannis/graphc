#include "Process.h"
#include "HostProcess.h"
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

void checkCancellation(const std::atomic<bool> *cancel) {
  if (cancel && cancel->load())
    throw Error("cancelled", "worker invocation cancelled");
}

void reap(posix::Child &child, Deadline deadline, const std::atomic<bool> *cancel) {
  int status = 0;
  while (child.pid > 0) {
    checkCancellation(cancel);
    int rc = child.pollExit(status);
    if (rc && rc != EINTR)
      check(rc);
    if (child.pid <= 0)
      break;
    if (Clock::now() >= deadline)
      throw Error("timeout", "execution worker failed to exit before its deadline");
    if (rc != EINTR)
      check(posix::delay(1));
  }
  if (WIFSIGNALED(status))
    throw Error(WTERMSIG(status) == SIGXCPU ? "timeout" : "worker_signal",
                "execution worker received signal " + std::to_string(WTERMSIG(status)));
  if (!WIFEXITED(status) || WEXITSTATUS(status))
    throw Error("worker", "execution worker failed");
}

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
    if (rc > 0) {
      if (pfd.revents & POLLNVAL)
        throw Error("worker", "invalid supervisor socket");
      return;
    }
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
  int pair[2];
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) < 0)
    check(errno);
  posix::Descriptor supervisor(pair[0]), remote(pair[1]);
  int fd = supervisor.fd;
  if (fcntl(fd, F_SETFL, O_NONBLOCK) < 0)
    check(errno);
  posix::Spawn setup;
  check(setup.init());
  bool group = kind != ProcessKind::Worker;
  short flags = 0;
  if (group) {
    flags |= POSIX_SPAWN_SETPGROUP;
    check(posix_spawnattr_setpgroup(&setup.attributes, 0));
  }
  check(posix_spawn_file_actions_adddup2(&setup.files, remote.fd, STDIN_FILENO));
  check(posix_spawn_file_actions_adddup2(&setup.files, remote.fd, STDOUT_FILENO));
  check(posix_spawn_file_actions_addopen(&setup.files, STDERR_FILENO, "/dev/null", O_WRONLY,
                                         0));
#ifdef __APPLE__
  int one = 1;
  if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)) < 0)
    check(errno);
  constexpr int SendFlags = 0;
  flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#else
  constexpr int SendFlags = MSG_NOSIGNAL;
  check(posix_spawn_file_actions_addclosefrom_np(&setup.files, 3));
#endif
  check(posix_spawnattr_setflags(&setup.attributes, flags));
  std::vector<char *> args;
  for (auto &arg : command)
    args.push_back(arg.data());
  args.push_back(nullptr);
  char *environment[] = {nullptr};
  pid_t pid;
  check(posix_spawn(&pid, args.front(), &setup.files, &setup.attributes, args.data(),
                    environment));
  posix::Child child(pid, group, kind == ProcessKind::TaskWorker);
  check(setup.finish());
  check(remote.finish());
  auto sendAll = [&](std::string_view bytes) {
    while (!bytes.empty()) {
      waitFor(fd, POLLOUT, deadline, pid, cancel);
      ssize_t n = send(fd, bytes.data(), bytes.size(), SendFlags);
      if (n < 0) {
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
          continue;
        check(errno);
      }
      if (!n || static_cast<size_t>(n) > bytes.size())
        throw Error("worker", "invalid supervisor socket write count");
      bytes.remove_prefix(static_cast<size_t>(n));
    }
  };
  for (auto part : input)
    sendAll(part);
  if (!onCall) {
    while (shutdown(fd, SHUT_WR) < 0) {
      int rc = errno;
      if (rc == ENOTCONN) {
        // A length-delimited worker can reply and close before our
        // half-close. Darwin reports ENOTCONN even with the reply queued.
        // Require a clean hangup, then still drain and check the child.
        pollfd peer{fd, POLLIN, 0};
        int ready = ::poll(&peer, 1, 0);
        if (ready > 0 && (peer.revents & POLLHUP) && !(peer.revents & (POLLERR | POLLNVAL)))
          break;
        if (ready < 0)
          rc = errno;
      }
      if (rc != EINTR)
        check(rc);
      checkCancellation(cancel);
      if (Clock::now() >= deadline)
        throw Error("timeout", "could not finish the worker request before its deadline");
    }
  }
  std::string response;
  while (true) {
    waitFor(fd, POLLIN, deadline, pid, cancel);
    char buffer[4096];
    ssize_t n = recv(fd, buffer, sizeof(buffer), 0);
    if (n == 0)
      break;
    if (n < 0) {
      if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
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
  reap(child, deadline, cancel);
  check(supervisor.finish());
  return response;
}
} // namespace graphc::detail
