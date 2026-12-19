// Standalone fault injection for the same task coordinator used by
// graph-runner. The child jobs are C fixtures, never generated code.
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum fault {
  NONE,
  CLOCK_RANGE,
  CLOCK_READ,
  PARENT_CLOSE,
  CHILD_CLOSE,
  WAIT_RETRY,
  WAIT_FAIL,
  BAD_GUARD
};
static enum fault fault;
static pid_t parent;
static unsigned samples;

static int sample(clockid_t id, struct timespec *ts) {
  ++samples;
  if (fault == CLOCK_RANGE) {
    *ts = (struct timespec){INT64_MAX, 0};
    return 0;
  }
  // The fourth sample occurs after fork and before the first poll.
  if (fault == CLOCK_READ && samples == 4) {
    errno = EIO;
    return -1;
  }
  return clock_gettime(id, ts);
}
static int close_once(int fd) {
  int rc = close(fd);
  if (!rc && (fault == (getpid() == parent ? PARENT_CLOSE : CHILD_CLOSE))) {
    fault = NONE;
    errno = EIO;
    return -1;
  }
  return rc;
}
static pid_t checked_wait(pid_t pid, int *status, int flags) {
  if (fault == WAIT_RETRY || fault == WAIT_FAIL) {
    errno = fault == WAIT_RETRY ? EINTR : EIO;
    fault = NONE;
    return -1;
  }
  return waitpid(pid, status, flags);
}

#define clock_gettime sample
#define close close_once
#define waitpid checked_wait
#include "Tasks.c"
#undef waitpid
#undef close
#undef clock_gettime

static void add_one(const int64_t *in, int64_t *out) {
  if (fault == BAD_GUARD)
    gc_task_guard(0, 0, 0, 0);
  *out = *in + 1;
}

static void check(enum fault mode, int expected) {
  const GCTaskPlan plan = {
      1,
      2000,
      1,
      1,
      8,
      2,
      {{add_one, 1, 1, 0, {{0, 0, 1}}}, {add_one, 1, 1, 0, {{1, 0, 1}}}}};
  int64_t value = 40;
  GCTaskCounters stats;
  GCTaskOutcome result;
  fault = mode;
  samples = 0;
  assert(gc_task_run(&plan, &value, NULL, &result, &stats) == expected);
  assert(result.result[0] == (expected == GC_TASK_OK ? 42 : 0));
  if (mode == PARENT_CLOSE || mode == CLOCK_READ || mode == WAIT_FAIL)
    assert(stats.started == 1 && stats.cancelled == 1);
  assert(waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD);
}

int main(void) {
  parent = getpid();
  assert(gc_task_install());
  check(NONE, GC_TASK_OK);
  check(CLOCK_RANGE, GC_TASK_SYSTEM);
  check(CLOCK_READ, GC_TASK_SYSTEM);
  check(PARENT_CLOSE, GC_TASK_SYSTEM);
  check(CHILD_CLOSE, GC_TASK_ISOLATION);
  check(WAIT_RETRY, GC_TASK_OK);
  check(WAIT_FAIL, GC_TASK_SYSTEM);
  check(BAD_GUARD, GC_TASK_SYSTEM);
  // A failure in a prior invocation must not make a later one fail.
  check(NONE, GC_TASK_OK);
  return 0;
}
