#include "Process.h"
#include "HostProcess.h"
#include "graphc/Runtime/Protocol.h"
#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <memory>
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
struct Sockets {
  posix::Descriptor local, remote;
};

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

void checkExit(int status) {
  if (WIFSIGNALED(status))
    throw Error(WTERMSIG(status) == SIGXCPU ? "timeout" : "worker_signal",
                "execution worker received signal " + std::to_string(WTERMSIG(status)));
  if (!WIFEXITED(status) || WEXITSTATUS(status))
    throw Error("worker", "execution worker failed");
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
  checkExit(status);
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

#ifdef __APPLE__
constexpr int SendFlags = 0;
#else
constexpr int SendFlags = MSG_NOSIGNAL;
#endif

Sockets sockets() {
  int pair[2];
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) < 0)
    check(errno);
  Sockets result{posix::Descriptor(pair[0]), posix::Descriptor(pair[1])};
  if (fcntl(result.local.fd, F_SETFL, O_NONBLOCK) < 0)
    check(errno);
#ifdef __APPLE__
  for (int fd : pair) {
    int one = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)) < 0)
      check(errno);
  }
#endif
  return result;
}

std::unique_ptr<posix::Child> launch(std::vector<std::string> command, int remote, bool group,
                                     bool graceful) {
  if (command.empty() || !command.front().starts_with('/'))
    throw Error("worker", "invalid child configuration");
  posix::Spawn setup;
  check(setup.init());
  short flags = 0;
  if (group) {
    flags |= POSIX_SPAWN_SETPGROUP;
    check(posix_spawnattr_setpgroup(&setup.attributes, 0));
  }
  check(posix_spawn_file_actions_adddup2(&setup.files, remote, STDIN_FILENO));
  check(posix_spawn_file_actions_adddup2(&setup.files, remote, STDOUT_FILENO));
  check(posix_spawn_file_actions_addopen(&setup.files, STDERR_FILENO, "/dev/null", O_WRONLY,
                                         0));
#ifdef __APPLE__
  flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#else
  check(posix_spawn_file_actions_addclosefrom_np(&setup.files, 3));
#endif
  check(posix_spawnattr_setflags(&setup.attributes, flags));
  std::vector<char *> args;
  for (auto &arg : command)
    args.push_back(arg.data());
  args.push_back(nullptr);
  char *environment[] = {nullptr};
  auto child = std::make_unique<posix::Child>(-1, group, graceful);
  pid_t pid;
  check(posix_spawn(&pid, args.front(), &setup.files, &setup.attributes, args.data(),
                    environment));
  child->pid = pid;
  check(setup.finish());
  return child;
}

uint64_t elapsed(Deadline start) {
  return duration_cast<nanoseconds>(Clock::now() - start).count();
}

uint64_t number(std::string_view bytes) {
  uint64_t value = 0;
  for (unsigned char byte : bytes)
    value = (value << 8) | byte;
  return value;
}

struct BrokenPipe : Error {
  BrokenPipe() : Error("worker", "cannot send to closed worker socket") {}
};

void sendAll(int fd, std::string_view bytes, Deadline deadline, pid_t pid,
             const std::atomic<bool> *cancel) {
  while (!bytes.empty()) {
    waitFor(fd, POLLOUT, deadline, pid, cancel);
    ssize_t n = send(fd, bytes.data(), bytes.size(), SendFlags);
    if (n < 0) {
      if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
        continue;
      if (errno == EPIPE)
        throw BrokenPipe();
      check(errno);
    }
    if (!n || static_cast<size_t>(n) > bytes.size())
      throw Error("worker", "invalid supervisor socket write count");
    bytes.remove_prefix(static_cast<size_t>(n));
  }
}

std::string receiveExact(int fd, size_t count, Deadline deadline, pid_t pid,
                         const std::atomic<bool> *cancel) {
  std::string bytes(count, '\0');
  size_t offset = 0;
  while (offset < count) {
    waitFor(fd, POLLIN, deadline, pid, cancel);
    ssize_t n = recv(fd, bytes.data() + offset, count - offset, 0);
    if (n < 0) {
      if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
        continue;
      check(errno);
    }
    if (!n)
      throw Error("worker", "incomplete test template response");
    offset += static_cast<size_t>(n);
  }
  return bytes;
}

void sendDescriptor(int fd, int remote, Deadline deadline, pid_t pid,
                    const std::atomic<bool> *cancel) {
  char request = TemplateActivation;
  iovec payload{&request, 1};
  alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))]{};
  msghdr message{};
  message.msg_iov = &payload;
  message.msg_iovlen = 1;
  message.msg_control = control;
  message.msg_controllen = sizeof(control);
  auto *descriptor = CMSG_FIRSTHDR(&message);
  descriptor->cmsg_len = CMSG_LEN(sizeof(int));
  descriptor->cmsg_level = SOL_SOCKET;
  descriptor->cmsg_type = SCM_RIGHTS;
  std::memcpy(CMSG_DATA(descriptor), &remote, sizeof(remote));
  while (true) {
    waitFor(fd, POLLOUT, deadline, pid, cancel);
    auto n = sendmsg(fd, &message, SendFlags);
    if (n == 1)
      return;
    if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
      continue;
    throw Error("worker", "cannot transfer a test socket to its template");
  }
}

std::string exchange(ProcessKind kind, int fd, pid_t pid,
                     std::span<const std::string_view> input, Deadline deadline, size_t limit,
                     const OnCall &onCall, const std::atomic<bool> *cancel,
                     WorkerTimings *timings, bool templated = false) {
  auto beforeTransfer = Clock::now();
  try {
    for (auto part : input)
      sendAll(fd, part, deadline, pid, cancel);
    if (timings)
      timings->transferred = true;
  } catch (const BrokenPipe &) {
    if (!templated)
      throw;
    // Drain the private socket for the activation receipt, and collect the
    // exact child exit separately. Sending failed before the complete input.
  }
  if (timings)
    timings->transfer += elapsed(beforeTransfer);
  // Template activations have exact lengths and no intermediate calls.
  // Darwin can return EPIPE when a fast activation closes before half-close.
  if (!onCall && !templated) {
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
  const auto beforeResponse = timings ? Clock::now() : Deadline{};
  Deadline activation{};
  bool linkSeen = false;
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
    if (!templated && timings && !linkSeen && response.starts_with(TestLinkMagic) &&
        response.size() >= TestLinkMagic.size() + 8) {
      linkSeen = true;
      ++timings->links;
      timings->link += number(std::string_view(response).substr(TestLinkMagic.size(), 8));
      response.erase(0, TestLinkMagic.size() + 8);
    }
    if (timings && !timings->activated && response.starts_with(TestRunMagic)) {
      timings->activated = true;
      activation = Clock::now();
      response.erase(0, TestRunMagic.size());
    }
    if (response.size() > limit)
      throw Error(kind == ProcessKind::Provider ? "capability_response" : "worker",
                  "oversized child response");
    if (onCall && (response.starts_with(CallMagic) || response.starts_with(StreamMagic) ||
                   response.starts_with(ProfileMagic))) {
      if (auto result = onCall(response)) {
        sendAll(fd, *result, deadline, pid, cancel);
        response.clear();
      }
    }
  }
  if (timings) {
    if (activation == Deadline{})
      timings->setup += elapsed(beforeResponse);
    else {
      timings->setup += duration_cast<nanoseconds>(activation - beforeResponse).count();
      timings->response += elapsed(activation);
    }
  }
  if ((response.starts_with(CallMagic) || response.starts_with(StreamMagic) ||
       response.starts_with(ProfileMagic)) &&
      kind == ProcessKind::Worker)
    throw Error("worker", "unexpected or truncated worker call");
  return response;
}
} // namespace

std::string supervise(ProcessKind kind, std::vector<std::string> command,
                      std::span<const std::string_view> input, Deadline deadline,
                      size_t limit, const OnCall &onCall, const std::atomic<bool> *cancel,
                      WorkerTimings *timings) {
  checkCancellation(cancel);
  if (kind != ProcessKind::Worker && onCall)
    throw Error("worker", "invalid child configuration");
  if (Clock::now() >= deadline)
    throw Error("timeout", "expired execution deadline");
  auto started = Clock::now();
  auto pair = sockets();
  auto child = launch(std::move(command), pair.remote.fd, kind != ProcessKind::Worker,
                      kind == ProcessKind::TaskWorker);
  if (timings) {
    timings->startup += elapsed(started);
    ++timings->processes;
  }
  check(pair.remote.finish());
  auto response = exchange(kind, pair.local.fd, child->pid, input, deadline, limit, onCall,
                           cancel, timings);
  const auto beforeExit = timings ? Clock::now() : Deadline{};
  reap(*child, deadline, cancel);
  if (timings)
    timings->exit += elapsed(beforeExit);
  check(pair.local.finish());
  return response;
}

struct WorkerTemplate::State {
  Sockets control = sockets();
  std::unique_ptr<posix::Child> child;
};

WorkerTemplate::WorkerTemplate(const std::string &binary, std::string_view workerStamp,
                               std::span<const std::string_view> plan, Deadline deadline,
                               const std::atomic<bool> *cancel, WorkerTimings &timings)
    : state(std::make_unique<State>()) {
  auto start = Clock::now();
  auto &control = state->control;
  state->child = launch({binary, "--test-template"}, control.remote.fd, true, true);
  timings.startup += elapsed(start);
  check(control.remote.finish());
  auto fd = control.local.fd;
  auto pid = state->child->pid;
  for (auto part : plan)
    sendAll(fd, part, deadline, pid, cancel);
  auto stamp = std::string(TestLinkMagic);
  stamp += workerStamp;
  auto reply = receiveExact(fd, stamp.size() + 8, deadline, pid, cancel);
  if (!reply.starts_with(stamp))
    throw Error("worker", "test template implementation mismatch");
  ++timings.links;
  timings.link += number(std::string_view(reply).substr(stamp.size()));
}

WorkerTemplate::~WorkerTemplate() = default;

std::optional<std::string> WorkerTemplate::run(std::span<const std::string_view> input,
                                               Deadline deadline, size_t limit,
                                               const std::atomic<bool> *cancel,
                                               WorkerTimings &timings) {
  auto start = Clock::now();
  auto pair = sockets();
  auto control = state->control.local.fd;
  auto pid = state->child->pid;
  sendDescriptor(control, pair.remote.fd, deadline, pid, cancel);
  auto child = number(receiveExact(control, 8, deadline, pid, cancel));
  check(pair.remote.finish());
  if (child <= 1 || child > std::numeric_limits<pid_t>::max() || child == uint64_t(pid))
    throw Error("worker", "invalid isolated test PID");
  timings.startup += elapsed(start);
  ++timings.processes;
  // The template blocks until this acknowledgement before reaping the child.
  // The PID remains reserved throughout response and footprint validation.
  auto response = exchange(ProcessKind::Worker, pair.local.fd, child, input, deadline, limit,
                           {}, cancel, &timings, true);
  const auto beforeExit = Clock::now();
  sendAll(control, std::string_view(&TemplateComplete, 1), deadline, pid, cancel);
  auto status = number(receiveExact(control, 8, deadline, pid, cancel));
  timings.exit += elapsed(beforeExit);
  if (status > std::numeric_limits<int>::max())
    throw Error("worker", "invalid isolated test exit status");
  check(pair.local.finish());
  if (!timings.transferred && !timings.activated) {
    // TestRunMagic is sent synchronously before entering generated code.
    // We drained to EOF and observed exit without it. Only this case can
    // proceed on the standalone path after a template socket fails.
    if (WIFSIGNALED(status))
      checkExit(static_cast<int>(status));
    ++timings.templateFallbacks;
    ++timings.templateStartupFailures;
    return std::nullopt;
  }
  checkExit(static_cast<int>(status));
  if (!timings.transferred)
    throw BrokenPipe();
  return response;
}
} // namespace graphc::detail
