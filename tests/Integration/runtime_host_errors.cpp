// Faults are local to this child. Exercise the same socket, spawn and wait
// paths as a provider request. No replacement function enters a real worker.
#include "Process.h"
#include "graphc/Runtime/Protocol.h"
#include <algorithm>
#include <cassert>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdio>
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

namespace {
enum Fault {
  None,
  Interrupt,
  ZeroSend,
  Shutdown,
  Connected,
  EarlyReply,
  EarlyFailure,
  ClosePeer,
  CloseParent,
  Destroy,
  WaitLost,
  Denied,
  Unreapable,
};
Fault fault;
int sends, receives, shutdowns, closes, attributes, actions, signals, waits;
bool interruptedObservation, interruptedCollection;
constexpr pid_t simulated = INT_MAX;

int injectClose(int fd) {
  ++closes;
  int rc = ::close(fd);
  if ((fault == ClosePeer && closes == 1) || (fault == CloseParent && closes == 2)) {
    assert(!rc);
    errno = EINTR;
    return -1;
  }
  return rc;
}
int injectAttribute(posix_spawnattr_t *attr) {
  ++attributes;
  int rc = posix_spawnattr_destroy(attr);
  return fault == Destroy ? EIO : rc;
}
int injectAction(posix_spawn_file_actions_t *files) {
  ++actions;
  return posix_spawn_file_actions_destroy(files);
}
ssize_t injectSend(int fd, const void *buf, size_t length, int flags) {
  if (++sends == 1 && fault == Interrupt) {
    errno = EINTR;
    return -1;
  }
  if (fault == ZeroSend)
    return 0;
  return ::send(fd, buf, std::min<size_t>(length, 2), flags);
}
ssize_t injectReceive(int fd, void *buf, size_t length, int flags) {
  if (++receives == 1 && fault == Interrupt) {
    errno = EINTR;
    return -1;
  }
  return ::recv(fd, buf, length, flags);
}
int injectShutdown(int fd, int how) {
  ++shutdowns;
  if (fault == Connected) {
    errno = ENOTCONN;
    return -1;
  }
  if (fault == EarlyReply || fault == EarlyFailure) {
    // Pin the actual exited child before shutdown so the peer is known
    // closed and any reply is still queued. No scheduling assumptions.
    siginfo_t info{};
    assert(!::waitid(P_ALL, 0, &info, WEXITED | WNOWAIT) && info.si_pid > 0);
    int rc = ::shutdown(fd, how);
    // Some kernels report success. Exercise Darwin's ENOTCONN everywhere.
    assert(!rc || errno == ENOTCONN);
    errno = ENOTCONN;
    return -1;
  }
  if (fault == Shutdown || (fault == Interrupt && shutdowns == 1)) {
    errno = fault == Shutdown ? EIO : EINTR;
    return -1;
  }
  return ::shutdown(fd, how);
}
int injectWait(idtype_t type, id_t pid, siginfo_t *info, int flags) {
  if (fault == Interrupt && !std::exchange(interruptedObservation, true)) {
    errno = EINTR;
    return -1;
  }
  if (pid != simulated)
    return ::waitid(type, pid, info, flags);
  assert(type == P_PID && (flags & WNOWAIT));
  if (fault == WaitLost) {
    errno = ECHILD;
    return -1;
  }
  info->si_pid = fault == Unreapable ? 0 : simulated;
  return 0;
}
int injectKill(pid_t pid, int signal) {
  if (pid != simulated && pid != -simulated)
    return ::kill(pid, signal);
  ++signals;
  errno = EPERM;
  return -1;
}
pid_t injectCollect(pid_t pid, int *status, int flags) {
  if (fault == Interrupt && !std::exchange(interruptedCollection, true)) {
    errno = EINTR;
    return -1;
  }
  if (pid != simulated)
    return ::waitpid(pid, status, flags);
  ++waits;
  if (fault == Unreapable) {
    assert(flags & WNOHANG);
    return 0;
  }
  *status = 0;
  return pid;
}
} // namespace

#define close injectClose
#define posix_spawnattr_destroy injectAttribute
#define posix_spawn_file_actions_destroy injectAction
#define send injectSend
#define recv injectReceive
#define shutdown injectShutdown
#define waitid injectWait
#define waitpid injectCollect
#define kill injectKill
#include "Process.cpp"
#undef close
#undef posix_spawnattr_destroy
#undef posix_spawn_file_actions_destroy
#undef send
#undef recv
#undef shutdown
#undef waitid
#undef waitpid
#undef kill

int main() {
  using namespace graphc::detail;
  using namespace std::chrono;
  for (auto mode :
       {None, Interrupt, ZeroSend, Shutdown, Connected, ClosePeer, CloseParent, Destroy}) {
    fault = mode;
    sends = receives = shutdowns = closes = attributes = actions = 0;
    std::string_view input[] = {"first", "\nsecond\n"};
    bool succeeds = fault == None || fault == Interrupt;
    try {
      auto reply = supervise(ProcessKind::Provider, {"/bin/cat"}, input,
                             steady_clock::now() + seconds(3), 64);
      assert(succeeds && reply == "first\nsecond\n");
      assert(sends >= 7 && receives >= 2 && shutdowns == (mode == Interrupt ? 2 : 1));
      if (mode == Interrupt)
        assert(interruptedObservation && interruptedCollection);
    } catch (const graphc::Error &error) {
      if (succeeds || error.code != "worker")
        std::fprintf(stderr, "mode %d: %s (%s)\n", static_cast<int>(mode), error.what(),
                     error.code.c_str());
      assert(!succeeds && error.code == "worker");
    }
    // Both owned ends are consumed exactly once, even on EINTR. No child
    // survives a setup error between successful spawn and the first write.
    assert(closes == 2 && actions == 1 && attributes == 1);
    int status;
    assert(::waitpid(-1, &status, WNOHANG) < 0 && errno == ECHILD);
  }
  fault = EarlyReply;
  std::string_view line[] = {"first\n"};
  assert(supervise(ProcessKind::Worker, {"/usr/bin/head", "-n", "1"}, line,
                   steady_clock::now() + seconds(3), 64) == "first\n");
  fault = EarlyFailure;
  try {
    supervise(ProcessKind::Worker, {"/usr/bin/false"}, {}, steady_clock::now() + seconds(3),
              64);
    assert(false);
  } catch (const graphc::Error &error) {
    assert(error.code == "worker" &&
           std::string_view(error.what()) == "execution worker failed");
  }
  int status;
  fault = WaitLost;
  {
    posix::Child child(simulated, true, true);
    assert(child.pollExit(status) == ECHILD);
  }
  {
    posix::Child failedTask(simulated, true, true);
  }
  assert(!signals && !waits);
  fault = Denied;
  {
    posix::Child child(simulated, true);
    assert(child.pollExit(status) == EPERM);
  }
  assert(signals && waits == 1);
  fault = Unreapable;
  {
    posix::Child child(simulated, true);
  }
  assert(waits == 2);
}
