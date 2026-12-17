#include "Filter.h"

#ifdef GRAPHC_SECCOMP
#include <cerrno>
#include <cstddef>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace graphc::worker {
bool restrictExecution([[maybe_unused]] bool external) noexcept {
#ifdef GRAPHC_SECCOMP
#if defined(__x86_64__) && !defined(__ILP32__)
  constexpr unsigned architecture = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__) && defined(__AARCH64EL__)
  constexpr unsigned architecture = AUDIT_ARCH_AARCH64;
#else
#error "Unsupported Linux ABI for GRAPHC_SECCOMP"
#endif
  // Check the syscall ABI before interpreting numbers. Use only the native
  // syscall numbers. Only a brokered session can read its supervisor socket.
  unsigned readAction = external ? SECCOMP_RET_ALLOW : SECCOMP_RET_ERRNO | EPERM;
  sock_filter rules[]{BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, arch)),
                      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, architecture, 1, 0),
                      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
                      BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
#ifdef GRAPHC_SANITIZED
                      // ASan queries the alternate signal stack at no-return call sites.
                      // Permit only a null first argument (read status, never replace it).
                      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_sigaltstack, 0, 6),
                      BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, args[0])),
                      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, 3),
                      BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, args[0]) + 4),
                      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, 1),
                      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
                      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
#endif
                      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_exit_group, 0, 1),
                      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
                      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_exit, 0, 1),
                      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
                      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_read, 0, 4),
                      BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, args[0])),
                      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, STDIN_FILENO, 0, 1),
                      BPF_STMT(BPF_RET | BPF_K, readAction),
                      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
                      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_write, 0, 3),
                      BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, args[0])),
                      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, STDOUT_FILENO, 0, 1),
                      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
                      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM)};
  sock_fprog filter{sizeof(rules) / sizeof(*rules), rules};
  // TSYNC can report a positive failing thread ID. Only zero indicates success.
  if (syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, &filter) != 0)
    return false;
  return syscall(SYS_getpid) == -1 && errno == EPERM;
#else
  return true;
#endif
}
} // namespace graphc::worker
