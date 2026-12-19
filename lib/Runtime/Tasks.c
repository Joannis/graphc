// Shared scheduler for linked commands and the execution worker. Use
// private pipes and a separate address space for every activation. The
// parent alone can schedule jobs, release channels and commit a result.
#ifndef GRAPHC_TASK_RUNTIME_H
#include "TaskRuntime.h"
#endif
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t gc_interrupted;
static int gc_in_task;
static void gc_interrupt(int signal_number) { gc_interrupted = signal_number; }

int gc_task_install(void) {
  struct sigaction action = {0};
  if (sigemptyset(&action.sa_mask))
    return 0;
  action.sa_handler = SIG_DFL;
  if (sigaction(SIGCHLD, &action, NULL))
    return 0;
  action.sa_handler = gc_interrupt;
  if (sigaction(SIGINT, &action, NULL) || sigaction(SIGTERM, &action, NULL))
    return 0;
  sigset_t signals;
  return !sigemptyset(&signals) && !sigaddset(&signals, SIGINT) &&
         !sigaddset(&signals, SIGTERM) && !sigprocmask(SIG_UNBLOCK, &signals, NULL);
}

int gc_task_child(void) { return gc_in_task; }

static _Noreturn void gc_complete(const GCTaskOutcome *out) {
  const char *bytes = (const char *)out;
  size_t size = sizeof(*out);
  while (size) {
    ssize_t n = write(STDOUT_FILENO, bytes, size);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      _Exit(2);
    size -= (size_t)n;
    bytes += n;
  }
  _Exit(0);
}

void gc_task_guard(int64_t code, uint64_t high, uint64_t low, uint64_t site) {
  // Zero is the successful reply tag. A malformed trap must never publish
  // a zero-filled result as if a job had completed normally.
  if (code <= 0)
    _Exit(2);
  GCTaskOutcome outcome = {code, high, low, site, {0}};
  gc_complete(&outcome);
}

int gc_task_validate(const GCTaskPlan *p) {
  if (!p || !p->workers || p->workers > GC_TASK_WORKERS || p->count < 2 ||
      p->count > GC_TASK_JOBS || !p->deadline_ms || p->deadline_ms > 60000 ||
      p->input_width > GC_TASK_SLOTS || !p->output_width || p->output_width > GC_TASK_SLOTS)
    return 0;
  unsigned bytes = 0, error = 0, receivers = 0;
  for (unsigned i = 0; i < p->count; ++i) {
    const GCTask *job = p->jobs + i;
    if (!job->call || job->count > GC_TASK_ARGS || !job->width || job->width > GC_TASK_SLOTS)
      return 0;
    if (i + 1 == p->count) {
      if (job->error_width || job->width != p->output_width)
        return 0;
    } else {
      bytes += job->width * sizeof(int64_t);
      if (job->error_width) {
        if (job->width < 3 || job->error_width > job->width - 2 || p->output_width < 3 ||
            job->error_width > p->output_width - 2 || (error && job->error_width != error))
          return 0;
        error = job->error_width;
      }
    }
    unsigned words = 0;
    for (unsigned k = 0; k < job->count; ++k) {
      GCTaskInput arg = job->args[k];
      if (arg.source > i || !arg.width || arg.width > GC_TASK_SLOTS - words)
        return 0;
      words += arg.width;
      if (!arg.source) {
        if (arg.offset > p->input_width || arg.width > p->input_width - arg.offset)
          return 0;
      } else {
        const GCTask *producer = p->jobs + arg.source - 1;
        unsigned offset = producer->error_width ? 1 : 0;
        if (arg.offset != offset ||
            arg.width != producer->width - offset - producer->error_width)
          return 0;
        receivers |= 1u << (arg.source - 1);
      }
    }
  }
  return bytes == p->channel_bytes && receivers == (1u << (p->count - 1)) - 1;
}

struct gc_slot {
  pid_t pid;
  int fd, done, eof;
  size_t received;
  GCTaskOutcome value;
};

static inline int64_t gc_now(void) {
  struct timespec time;
  // Reserve the maximum group deadline and one second of rounding space.
  if (clock_gettime(CLOCK_MONOTONIC, &time) || time.tv_sec < 0 ||
      time.tv_sec > INT64_MAX / 1000000000 - 61 || time.tv_nsec < 0 ||
      time.tv_nsec >= 1000000000)
    return -1;
  return (int64_t)time.tv_sec * 1000000000 + time.tv_nsec;
}

static int gc_reap(struct gc_slot *slot, int cancel) {
  int status;
  // Do not block on a child we could not stop. ESRCH can mean that it
  // exited just before cancellation. waitpid still owns the final verdict.
  int failed = cancel && kill(slot->pid, SIGKILL) && errno != ESRCH;
  pid_t result;
  do {
    result = waitpid(slot->pid, &status, cancel && !failed ? 0 : WNOHANG);
  } while (result < 0 && errno == EINTR);
  // EOF is not proof of process exit. Keep enforcing the group deadline
  // even when a child closes its pipe and then stops making progress.
  if (!result && !cancel)
    return GC_TASK_OK;
  // Retain a possibly live child for the cancellation pass. ECHILD means
  // this process no longer owns the pid, which must never be signalled.
  if (!cancel && result < 0 && errno != ECHILD)
    return GC_TASK_SYSTEM;
  int closed = !close(slot->fd);
  pid_t expected = slot->pid;
  slot->pid = 0;
  if (failed || result != expected || !closed)
    return GC_TASK_SYSTEM;
  if (cancel)
    return GC_TASK_OK;
  if (WIFSIGNALED(status) && WTERMSIG(status) == SIGXCPU)
    return GC_TASK_TIMEOUT;
  if (WIFEXITED(status) && WEXITSTATUS(status) == 3)
    return GC_TASK_ISOLATION;
  if (!WIFEXITED(status) || WEXITSTATUS(status) || slot->received != sizeof(slot->value))
    return GC_TASK_SYSTEM;
  slot->done = 1;
  return GC_TASK_OK;
}

static int gc_stop(struct gc_slot *slots, unsigned first, unsigned end, unsigned *running,
                   GCTaskCounters *stats) {
  int result = GC_TASK_OK;
  for (unsigned i = first; i < end; ++i) {
    if (slots[i].pid <= 0)
      continue;
    if (gc_reap(&slots[i], 1))
      result = GC_TASK_SYSTEM;
    --*running;
    ++stats->cancelled;
  }
  return result;
}

// A setup failure already aborts the group. Attempt both closes exactly
// once. Never retry a failed close on a possibly recycled descriptor.
static inline int gc_pipe_failure(int reader, int writer, int failure) {
  int a = close(reader);
  int b = close(writer);
  return a || b ? GC_TASK_SYSTEM : failure;
}

static int gc_start(const GCTaskPlan *p, unsigned i, struct gc_slot *slots,
                    const int64_t *input, GCTaskRestrict restrict_child) {
  const GCTask *job = p->jobs + i;
  int64_t words[GC_TASK_SLOTS] = {0};
  unsigned at = 0;
  for (unsigned k = 0; k < job->count; ++k) {
    GCTaskInput arg = job->args[k];
    const int64_t *source = arg.source ? slots[arg.source - 1].value.result : input;
    memcpy(words + at, source + arg.offset, arg.width * sizeof(int64_t));
    at += arg.width;
  }
  int fd[2];
  if (pipe(fd) < 0)
    return GC_TASK_SYSTEM;
  // A standalone command may begin with a closed standard descriptor.
  // Reserve those numbers for the child's isolated reply channel.
  for (int end = 0; end < 2; ++end) {
    if (fd[end] > STDERR_FILENO)
      continue;
    int copy = fcntl(fd[end], F_DUPFD, STDERR_FILENO + 1);
    if (copy < 0)
      return gc_pipe_failure(fd[0], fd[1], GC_TASK_ISOLATION);
    int closed = !close(fd[end]);
    fd[end] = copy;
    if (!closed)
      return gc_pipe_failure(fd[0], fd[1], GC_TASK_SYSTEM);
  }
  if (fcntl(fd[0], F_SETFL, O_NONBLOCK) < 0)
    return gc_pipe_failure(fd[0], fd[1], GC_TASK_SYSTEM);
  pid_t child = fork();
  if (child == 0) {
    if (close(fd[0]) || (close(STDIN_FILENO) && errno != EBADF))
      _Exit(3);
    for (unsigned j = 0; j < p->count; ++j)
      if (slots[j].pid > 0 && close(slots[j].fd))
        _Exit(3);
    if (dup2(fd[1], STDOUT_FILENO) < 0 || close(fd[1]))
      _Exit(3);
    gc_in_task = 1;
    GCTaskOutcome outcome = {0};
    if (restrict_child && !restrict_child())
      _Exit(3);
    job->call(words, outcome.result);
    gc_complete(&outcome);
  }
  if (child < 0)
    return gc_pipe_failure(fd[0], fd[1], GC_TASK_SYSTEM);
  // Register before closing the parent's writer. A close error must still
  // reach the cancellation pass and reap this child.
  slots[i].fd = fd[0];
  slots[i].pid = child;
  return close(fd[1]) ? GC_TASK_SYSTEM : GC_TASK_OK;
}

static int gc_receive(struct gc_slot *slot) {
  // A committed message needs exactly one complete frame, EOF and a
  // successful child exit. A killed writer cannot publish partial data.
  char extra;
  size_t remaining = sizeof(slot->value) - slot->received;
  char *dst = (char *)&slot->value + slot->received;
  ssize_t n = read(slot->fd, remaining ? dst : &extra, remaining ? remaining : 1);
  if (!n) {
    slot->eof = 1;
    return gc_reap(slot, 0);
  }
  if (n < 0)
    return errno == EINTR || errno == EAGAIN ? GC_TASK_OK : GC_TASK_SYSTEM;
  if (!remaining)
    return GC_TASK_INVALID;
  slot->received += (size_t)n;
  return GC_TASK_OK;
}

// Never turn a malformed Result into a successful channel by discarding
// its tag or ignoring a nonzero inactive payload. Ordinary final results
// also pass through the host's type-specific frame validator.
static int gc_valid_result(const GCTask *job, const GCTaskOutcome *value) {
  const int64_t *words = value->result;
  for (unsigned i = job->width; i < GC_TASK_SLOTS; ++i)
    if (words[i])
      return 0;
  if (!job->error_width)
    return 1;
  if (words[0] != 0 && words[0] != 1)
    return 0;
  unsigned split = job->width - job->error_width;
  unsigned first = words[0] ? split : 1;
  unsigned end = words[0] ? job->width : split;
  for (unsigned i = first; i < end; ++i)
    if (words[i])
      return 0;
  return 1;
}

int gc_task_run(const GCTaskPlan *p, const int64_t *input, GCTaskRestrict restrict_child,
                GCTaskOutcome *out, GCTaskCounters *stats) {
  if (!gc_task_validate(p) || (p->input_width && !input) || !out || !stats)
    return GC_TASK_INVALID;
  *stats = (GCTaskCounters){0};
  *out = (GCTaskOutcome){0};
  struct gc_slot slots[GC_TASK_JOBS] = {0};
  int64_t start = gc_now();
  if (start < 0)
    return GC_TASK_SYSTEM;
  int64_t deadline = start + (int64_t)p->deadline_ms * 1000000;
  unsigned running = 0, end = p->count;
  int status = GC_TASK_OK;
  for (;;) {
    int64_t now = gc_now();
    if (gc_interrupted || now < 0 || now >= deadline) {
      status = gc_interrupted ? GC_TASK_CANCELLED
               : now < 0      ? GC_TASK_SYSTEM
                              : GC_TASK_TIMEOUT;
      break;
    }
    for (unsigned i = 0; i < end && running < p->workers; ++i) {
      if (slots[i].done || slots[i].pid > 0)
        continue;
      const GCTask *job = p->jobs + i;
      unsigned ready = 1;
      for (unsigned k = 0; k < job->count; ++k) {
        unsigned source = job->args[k].source;
        if (source && !slots[source - 1].done)
          ready = 0;
      }
      if (!ready)
        continue;
      now = gc_now();
      if (gc_interrupted || now < 0 || now >= deadline) {
        status = gc_interrupted ? GC_TASK_CANCELLED
                 : now < 0      ? GC_TASK_SYSTEM
                                : GC_TASK_TIMEOUT;
        break;
      }
      status = gc_start(p, i, slots, input, restrict_child);
      if (slots[i].pid > 0) {
        ++stats->started;
        if (++running > stats->peak)
          stats->peak = running;
      }
      if (status)
        break;
    }
    if (status || !running)
      break;
    struct pollfd polls[GC_TASK_JOBS];
    int interval = 20;
    for (unsigned i = 0; i < end; ++i) {
      struct gc_slot *slot = slots + i;
      if (slot->pid > 0 && slot->eof)
        interval = 1;
      polls[i] = (struct pollfd){slot->pid > 0 && !slot->eof ? slot->fd : -1, POLLIN, 0};
    }
    now = gc_now();
    if (now < 0) {
      status = GC_TASK_SYSTEM;
      break;
    }
    if (gc_interrupted || now >= deadline)
      continue;
    int wait = (int)((deadline - now + 999999) / 1000000);
    // Bound the lost-wakeup window if a signal arrives just before poll.
    if (poll(polls, end, wait > interval ? interval : wait) < 0) {
      if (errno == EINTR)
        continue;
      status = GC_TASK_SYSTEM;
      break;
    }
    for (unsigned i = 0; i < end; ++i) {
      struct gc_slot *slot = slots + i;
      if (slot->pid <= 0 || (!slot->eof && !polls[i].revents))
        continue;
      status = slot->eof ? gc_reap(slot, 0) : gc_receive(slot);
      if (status)
        break;
      if (!slot->done)
        continue;
      --running;
      if (!gc_valid_result(&p->jobs[i], &slot->value)) {
        status = GC_TASK_INVALID;
        break;
      }
      if (slot->value.code || (p->jobs[i].error_width && !slot->value.result[0])) {
        // Only earlier declarations can supersede this failure. Finish
        // their dependencies, cancelling all speculative later work now.
        status = gc_stop(slots, i + 1, end, &running, stats);
        end = i;
        break;
      }
    }
    if (status)
      break;
  }
  if (gc_stop(slots, 0, p->count, &running, stats))
    return GC_TASK_SYSTEM;
  if (status)
    return status;
  if (end == p->count) {
    if (!slots[end - 1].done)
      return GC_TASK_INVALID;
    *out = slots[end - 1].value;
    return GC_TASK_OK;
  }
  if (slots[end].value.code) {
    *out = slots[end].value;
    return GC_TASK_GUARD;
  }
  unsigned error = p->jobs[end].error_width;
  memcpy(out->result + p->output_width - error,
         slots[end].value.result + p->jobs[end].width - error, error * sizeof(int64_t));
  return GC_TASK_OK;
}
