#pragma once

// Private supervisor operations. No code in this header runs in a filtered
// worker or a generated application. Each status is zero or an errno value.
#include <cerrno>
#include <csignal>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#ifdef __APPLE__
#include <libproc.h>
#endif

namespace graphc::detail::posix {

// Consume ownership before close, even on EINTR. Destructors are fallback
// cleanup on an already failing path. Normal callers must check finish().
struct Descriptor {
  int fd;
  explicit Descriptor(int fd) : fd(fd) {}
  Descriptor(const Descriptor &) = delete;
  Descriptor(Descriptor &&other) noexcept : fd(std::exchange(other.fd, -1)) {}
  [[nodiscard]] int finish() noexcept {
    int owned = std::exchange(fd, -1);
    return owned >= 0 && ::close(owned) ? errno : 0;
  }
  ~Descriptor() { (void)finish(); }
};

struct Spawn {
  posix_spawn_file_actions_t files;
  posix_spawnattr_t attributes;
  Spawn() = default;
  Spawn(const Spawn &) = delete;
  [[nodiscard]] int init() noexcept {
    if (int rc = posix_spawn_file_actions_init(&files))
      return rc;
    hasFiles = true;
    if (int rc = posix_spawnattr_init(&attributes))
      return rc;
    hasAttributes = true;
    return 0;
  }
  [[nodiscard]] int finish() noexcept {
    int attr = std::exchange(hasAttributes, false) ? posix_spawnattr_destroy(&attributes) : 0;
    int actions =
        std::exchange(hasFiles, false) ? posix_spawn_file_actions_destroy(&files) : 0;
    return attr ? attr : actions;
  }
  ~Spawn() { (void)finish(); }

private:
  bool hasFiles = false, hasAttributes = false;
};

// A signal wakes the caller to recheck cancellation and its absolute deadline.
[[nodiscard]] inline int delay(int milliseconds) noexcept {
  return ::poll(nullptr, 0, milliseconds) < 0 && errno != EINTR ? errno : 0;
}

struct Child {
  pid_t pid;
  bool group, tasks;
  explicit Child(pid_t pid, bool group = false, bool tasks = false)
      : pid(pid), group(group), tasks(tasks) {}
  Child(const Child &) = delete;

  // Keep the leader waitable until cleanup, so the process group ID cannot
  // be reused between observing exit and signalling descendants. ECHILD
  // ends our authority over the pid even when another error is in flight.
  [[nodiscard]] int observe(bool &ready, bool block = false) noexcept {
    siginfo_t info{};
    if (::waitid(P_PID, pid, &info, WEXITED | WNOWAIT | (block ? 0 : WNOHANG)) < 0)
      return waitError();
    ready = info.si_pid == pid;
    return 0;
  }
  [[nodiscard]] int collect(int &status, int flags) noexcept {
    pid_t waited = ::waitpid(pid, &status, flags);
    if (waited < 0)
      return waitError();
    if (waited)
      pid = -1;
    return 0;
  }
  [[nodiscard]] int pollExit(int &status) noexcept {
    if (group) {
      bool ready = false;
      int rc = observe(ready);
      if (rc || !ready)
        return rc;
      if (::kill(-pid, SIGKILL) < 0 && errno != ESRCH) {
        int error = errno;
#ifdef __APPLE__
        // Darwin reports EPERM for a group containing only its zombie
        // leader. Require positive confirmation while WNOWAIT pins the
        // leader. A second member or failed inspection remains an error.
        pid_t members[2]{};
        if (error == EPERM &&
            ::proc_listpids(PROC_PGRP_ONLY, pid, members, sizeof members) == sizeof(pid_t) &&
            members[0] == pid)
          error = 0;
#endif
        if (error)
          return error;
      }
      group = false;
    }
    return collect(status, WNOHANG);
  }

  ~Child() {
    if (pid <= 0)
      return;
    // Unwinding a failed launch, timeout or cancellation. Give task
    // coordinators a chance to reap workers before stopping their group.
    bool ready = false;
    int rc;
    do {
      rc = observe(ready);
    } while (rc == EINTR);
    if (pid <= 0)
      return;
    if (tasks && !rc && !ready && ::kill(pid, SIGTERM) == 0) {
      for (int attempt = 0; attempt < 50 && !ready; ++attempt) {
        if (delay(1))
          break;
        rc = observe(ready);
        if (pid <= 0)
          return;
        if (rc && rc != EINTR)
          break;
      }
    }
    // A refused kill cannot justify waiting forever for a live child.
    // ESRCH can still leave a waitable zombie, so always try to reap it.
    bool stopped = ready;
    if (group || !ready)
      stopped = ::kill(group ? -pid : pid, SIGKILL) == 0 || ready;
    int status;
    while (collect(status, stopped ? 0 : WNOHANG) == EINTR) {
    }
  }

private:
  int waitError() noexcept {
    int error = errno;
    if (error == ECHILD)
      pid = -1;
    return error;
  }
};
} // namespace graphc::detail::posix
