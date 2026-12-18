#include "../../tools/graph-runner/Filter.h"
#include "../../lib/Runtime/TaskRuntime.h"
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

// Verify the pure filter in both producers and the join. The coordinator
// must remain able to launch and reap the next job.
static void restrictedJob(const int64_t *in, int64_t *out) {
  if (syscall(SYS_getpid) != -1 || errno != EPERM ||
      syscall(SYS_read, STDIN_FILENO, nullptr, 0) != -1 || errno != EPERM)
    std::_Exit(2);
  *out = in[0] + in[1] + 1;
}

static int group() {
  GCTaskPlan plan{};
  plan.workers = 2;
  plan.deadline_ms = 2000;
  plan.channel_bytes = 16;
  plan.output_width = 1;
  plan.count = 3;
  plan.jobs[0] = plan.jobs[1] = {restrictedJob, 0, 1, 0, {}};
  plan.jobs[2] = {restrictedJob, 2, 1, 0, {{1, 0, 1}, {2, 0, 1}}};
  GCTaskOutcome value{};
  GCTaskCounters stats{};
  if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 || !gc_task_install())
    return 1;
  auto rc = gc_task_run(&plan, nullptr, graphc::worker::restrictTask, &value, &stats);
  return rc == GC_TASK_OK && stats.started == 3 && value.result[0] == 3 ? 0 : 2;
}

// This process installs the actual one-way worker filter. All test probes
// are local. The socket probe does not connect or transmit any data.
int main(int argc, char **argv) {
  if (argc > 1 && !std::strcmp(argv[1], "tasks"))
    return group();
  bool external = argc > 1;
  int pipeFD[2];
  if (pipe(pipeFD) || dup2(pipeFD[0], STDIN_FILENO) < 0 || write(pipeFD[1], "x", 1) != 1)
    return 8;
  if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 ||
      !graphc::worker::restrictExecution(external))
    return 1;
  if (open("/dev/null", O_RDONLY) != -1 || errno != EPERM)
    std::_Exit(2);
  if (socket(AF_INET, SOCK_STREAM, 0) != -1 || errno != EPERM)
    std::_Exit(3);
  if (syscall(SYS_write, STDERR_FILENO, "", 0) != -1 || errno != EPERM)
    std::_Exit(4);
  char byte{};
  if (syscall(SYS_read, pipeFD[0], &byte, 1) != -1 || errno != EPERM)
    std::_Exit(9);
  if (syscall(SYS_write, STDIN_FILENO, "", 0) != -1 || errno != EPERM)
    std::_Exit(10);
  auto received = syscall(SYS_read, STDIN_FILENO, &byte, 1);
  if (external ? (received != 1 || byte != 'x') : (received != -1 || errno != EPERM))
    std::_Exit(5);
  stack_t stack{};
  if (syscall(SYS_sigaltstack, &stack, nullptr) != -1 || errno != EPERM)
    std::_Exit(6);
  constexpr char ok[] = "restricted\n";
  auto sent = write(STDOUT_FILENO, ok, sizeof(ok) - 1);
  std::_Exit(sent == sizeof(ok) - 1 ? 0 : 7);
}
