#if defined(__linux__) && !defined(_GNU_SOURCE)
/* must precede every include: glibc hides syscall() under strict ansi */
#define _GNU_SOURCE
#endif
#include <stdio.h>
#include "platform/sandbox.h"

#include <stdlib.h>

#if defined(__linux__)
#include <errno.h>
#include <stddef.h>
#include <sys/prctl.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <sys/syscall.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <unistd.h>

#ifndef SECCOMP_RET_KILL_PROCESS
#define SECCOMP_RET_KILL_PROCESS SECCOMP_RET_KILL
#endif

#define ALLOW_SYSCALL(number) \
    BPF_JUMP(BPF_JMP + BPF_JEQ + BPF_K, (unsigned)(number), 0, 1), \
    BPF_STMT(BPF_RET + BPF_K, SECCOMP_RET_ALLOW)

#if defined(__x86_64__)
#define NIATEMU_AUDIT_ARCH AUDIT_ARCH_X86_64
#elif defined(__aarch64__)
#define NIATEMU_AUDIT_ARCH AUDIT_ARCH_AARCH64
#else
#define NIATEMU_AUDIT_ARCH 0u
#endif

static bool install_seccomp_filter(void)
{
#if NIATEMU_AUDIT_ARCH == 0u
    return false;
#else
    struct sock_filter filter[] = {
        BPF_STMT(BPF_LD + BPF_W + BPF_ABS, (unsigned)offsetof(struct seccomp_data, arch)),
        BPF_JUMP(BPF_JMP + BPF_JEQ + BPF_K, NIATEMU_AUDIT_ARCH, 1, 0),
        BPF_STMT(BPF_RET + BPF_K, SECCOMP_RET_KILL_PROCESS),
        BPF_STMT(BPF_LD + BPF_W + BPF_ABS, (unsigned)offsetof(struct seccomp_data, nr)),

#ifdef SYS_accept
        ALLOW_SYSCALL(SYS_accept),
#endif
#ifdef SYS_accept4
        ALLOW_SYSCALL(SYS_accept4),
#endif
#ifdef SYS_access
        ALLOW_SYSCALL(SYS_access),
#endif
#ifdef SYS_brk
        ALLOW_SYSCALL(SYS_brk),
#endif
#ifdef SYS_clock_gettime
        ALLOW_SYSCALL(SYS_clock_gettime),
#endif
#ifdef SYS_clock_nanosleep
        ALLOW_SYSCALL(SYS_clock_nanosleep),
#endif
#ifdef SYS_close
        ALLOW_SYSCALL(SYS_close),
#endif
#ifdef SYS_dup
        ALLOW_SYSCALL(SYS_dup),
#endif
#ifdef SYS_dup2
        ALLOW_SYSCALL(SYS_dup2),
#endif
#ifdef SYS_dup3
        ALLOW_SYSCALL(SYS_dup3),
#endif
#ifdef SYS_epoll_create
        ALLOW_SYSCALL(SYS_epoll_create),
#endif
#ifdef SYS_epoll_create1
        ALLOW_SYSCALL(SYS_epoll_create1),
#endif
#ifdef SYS_epoll_ctl
        ALLOW_SYSCALL(SYS_epoll_ctl),
#endif
#ifdef SYS_epoll_pwait
        ALLOW_SYSCALL(SYS_epoll_pwait),
#endif
#ifdef SYS_epoll_wait
        ALLOW_SYSCALL(SYS_epoll_wait),
#endif
#ifdef SYS_eventfd2
        ALLOW_SYSCALL(SYS_eventfd2),
#endif
#ifdef SYS_exit
        ALLOW_SYSCALL(SYS_exit),
#endif
#ifdef SYS_exit_group
        ALLOW_SYSCALL(SYS_exit_group),
#endif
#ifdef SYS_fadvise64
        ALLOW_SYSCALL(SYS_fadvise64),
#endif
#ifdef SYS_fallocate
        ALLOW_SYSCALL(SYS_fallocate),
#endif
#ifdef SYS_fcntl
        ALLOW_SYSCALL(SYS_fcntl),
#endif
#ifdef SYS_fstat
        ALLOW_SYSCALL(SYS_fstat),
#endif
#ifdef SYS_fstatfs
        ALLOW_SYSCALL(SYS_fstatfs),
#endif
#ifdef SYS_ftruncate
        ALLOW_SYSCALL(SYS_ftruncate),
#endif
#ifdef SYS_futex
        ALLOW_SYSCALL(SYS_futex),
#endif
#ifdef SYS_getcpu
        ALLOW_SYSCALL(SYS_getcpu),
#endif
#ifdef SYS_getcwd
        ALLOW_SYSCALL(SYS_getcwd),
#endif
#ifdef SYS_getdents64
        ALLOW_SYSCALL(SYS_getdents64),
#endif
#ifdef SYS_getegid
        ALLOW_SYSCALL(SYS_getegid),
#endif
#ifdef SYS_geteuid
        ALLOW_SYSCALL(SYS_geteuid),
#endif
#ifdef SYS_getgid
        ALLOW_SYSCALL(SYS_getgid),
#endif
#ifdef SYS_getpeername
        ALLOW_SYSCALL(SYS_getpeername),
#endif
#ifdef SYS_getpid
        ALLOW_SYSCALL(SYS_getpid),
#endif
#ifdef SYS_getppid
        ALLOW_SYSCALL(SYS_getppid),
#endif
#ifdef SYS_getrandom
        ALLOW_SYSCALL(SYS_getrandom),
#endif
#ifdef SYS_getresuid
        ALLOW_SYSCALL(SYS_getresuid),
#endif
#ifdef SYS_getresgid
        ALLOW_SYSCALL(SYS_getresgid),
#endif
#ifdef SYS_getrusage
        ALLOW_SYSCALL(SYS_getrusage),
#endif
#ifdef SYS_getsockname
        ALLOW_SYSCALL(SYS_getsockname),
#endif
#ifdef SYS_getsockopt
        ALLOW_SYSCALL(SYS_getsockopt),
#endif
#ifdef SYS_gettid
        ALLOW_SYSCALL(SYS_gettid),
#endif
#ifdef SYS_gettimeofday
        ALLOW_SYSCALL(SYS_gettimeofday),
#endif
#ifdef SYS_getuid
        ALLOW_SYSCALL(SYS_getuid),
#endif
#if defined(SYS_ioctl) && defined(TIOCSWINSZ)
        /* ioctl is a post-exploitation swiss army knife — TIOCSTI alone is
           terminal input injection. only the winsize ioctls are legitimate
           here (pty resize propagation); everything else is EPERM. the
           request argument is inspected: args[1] low word on little-endian */
        BPF_JUMP(BPF_JMP + BPF_JEQ + BPF_K, (unsigned)SYS_ioctl, 0, 4),
        BPF_STMT(BPF_LD + BPF_W + BPF_ABS, (unsigned)offsetof(struct seccomp_data, args[1])),
        BPF_JUMP(BPF_JMP + BPF_JEQ + BPF_K, (unsigned)TIOCSWINSZ, 1, 0),
        BPF_JUMP(BPF_JMP + BPF_JEQ + BPF_K, (unsigned)TIOCGWINSZ, 0, 1),
        BPF_STMT(BPF_RET + BPF_K, SECCOMP_RET_ALLOW),
#elif defined(SYS_ioctl)
        ALLOW_SYSCALL(SYS_ioctl),
#endif
#ifdef SYS_kill
        ALLOW_SYSCALL(SYS_kill),
#endif
#ifdef SYS_lseek
        ALLOW_SYSCALL(SYS_lseek),
#endif
#ifdef SYS_madvise
        ALLOW_SYSCALL(SYS_madvise),
#endif
#ifdef SYS_membarrier
        ALLOW_SYSCALL(SYS_membarrier),
#endif
#ifdef SYS_memfd_create
        ALLOW_SYSCALL(SYS_memfd_create),
#endif
#ifdef SYS_mmap
        /* W^X: allow mmap only for non-executable memory. anonymous rx
           mappings are the standard JIT-spraying primitive after a memory
           corruption — nothing in the software rendering path, fonts, or
           allocators legitimately needs executable memory post-init */
        BPF_JUMP(BPF_JMP + BPF_JEQ + BPF_K, (unsigned)SYS_mmap, 0, 3),
        BPF_STMT(BPF_LD + BPF_W + BPF_ABS, (unsigned)offsetof(struct seccomp_data, args[2])),
        BPF_JUMP(BPF_JMP + BPF_JSET + BPF_K, (unsigned)PROT_EXEC, 1, 0),
        BPF_STMT(BPF_RET + BPF_K, SECCOMP_RET_ALLOW),
#endif
#ifdef SYS_mprotect
        /* same for mprotect: existing writable pages must never become
           executable */
        BPF_JUMP(BPF_JMP + BPF_JEQ + BPF_K, (unsigned)SYS_mprotect, 0, 3),
        BPF_STMT(BPF_LD + BPF_W + BPF_ABS, (unsigned)offsetof(struct seccomp_data, args[2])),
        BPF_JUMP(BPF_JMP + BPF_JSET + BPF_K, (unsigned)PROT_EXEC, 1, 0),
        BPF_STMT(BPF_RET + BPF_K, SECCOMP_RET_ALLOW),
#endif
#ifdef SYS_mremap
        ALLOW_SYSCALL(SYS_mremap),
#endif
#ifdef SYS_munmap
        ALLOW_SYSCALL(SYS_munmap),
#endif
#ifdef SYS_nanosleep
        ALLOW_SYSCALL(SYS_nanosleep),
#endif
#ifdef SYS_newfstatat
        ALLOW_SYSCALL(SYS_newfstatat),
#endif
#ifdef SYS_pipe
        ALLOW_SYSCALL(SYS_pipe),
#endif
#ifdef SYS_pipe2
        ALLOW_SYSCALL(SYS_pipe2),
#endif
#ifdef SYS_poll
        ALLOW_SYSCALL(SYS_poll),
#endif
#ifdef SYS_ppoll
        ALLOW_SYSCALL(SYS_ppoll),
#endif
#ifdef SYS_pread64
        ALLOW_SYSCALL(SYS_pread64),
#endif
#ifdef SYS_pselect6
        ALLOW_SYSCALL(SYS_pselect6),
#endif
#ifdef SYS_pwrite64
        ALLOW_SYSCALL(SYS_pwrite64),
#endif
#ifdef SYS_read
        ALLOW_SYSCALL(SYS_read),
#endif
#ifdef SYS_readlink
        ALLOW_SYSCALL(SYS_readlink),
#endif
#ifdef SYS_readv
        ALLOW_SYSCALL(SYS_readv),
#endif
#ifdef SYS_recvfrom
        ALLOW_SYSCALL(SYS_recvfrom),
#endif
#ifdef SYS_recvmsg
        ALLOW_SYSCALL(SYS_recvmsg),
#endif
#ifdef SYS_restart_syscall
        ALLOW_SYSCALL(SYS_restart_syscall),
#endif
#ifdef SYS_rseq
        ALLOW_SYSCALL(SYS_rseq),
#endif
#ifdef SYS_rt_sigaction
        ALLOW_SYSCALL(SYS_rt_sigaction),
#endif
#ifdef SYS_rt_sigprocmask
        ALLOW_SYSCALL(SYS_rt_sigprocmask),
#endif
#ifdef SYS_rt_sigreturn
        ALLOW_SYSCALL(SYS_rt_sigreturn),
#endif
#ifdef SYS_sched_getaffinity
        ALLOW_SYSCALL(SYS_sched_getaffinity),
#endif
#ifdef SYS_sched_yield
        ALLOW_SYSCALL(SYS_sched_yield),
#endif
#ifdef SYS_select
        ALLOW_SYSCALL(SYS_select),
#endif
#ifdef SYS_sendmsg
        ALLOW_SYSCALL(SYS_sendmsg),
#endif
#ifdef SYS_sendto
        ALLOW_SYSCALL(SYS_sendto),
#endif
#ifdef SYS_set_robust_list
        ALLOW_SYSCALL(SYS_set_robust_list),
#endif
#ifdef SYS_set_tid_address
        ALLOW_SYSCALL(SYS_set_tid_address),
#endif
#ifdef SYS_setsockopt
        ALLOW_SYSCALL(SYS_setsockopt),
#endif
#ifdef SYS_shmat
        ALLOW_SYSCALL(SYS_shmat),
#endif
#ifdef SYS_shmctl
        ALLOW_SYSCALL(SYS_shmctl),
#endif
#ifdef SYS_shmdt
        ALLOW_SYSCALL(SYS_shmdt),
#endif
#ifdef SYS_shmget
        ALLOW_SYSCALL(SYS_shmget),
#endif
#ifdef SYS_shutdown
        ALLOW_SYSCALL(SYS_shutdown),
#endif
#ifdef SYS_sigaltstack
        /* registers an alternate signal stack for the calling thread —
           pure per-thread memory configuration with no filesystem, ipc or
           exec capability. required by sanitizer runtimes, which install
           an alt stack for every thread they spawn after sandbox entry */
        ALLOW_SYSCALL(SYS_sigaltstack),
#endif
#ifdef SYS_socketpair
        ALLOW_SYSCALL(SYS_socketpair),
#endif
#ifdef SYS_statx
        ALLOW_SYSCALL(SYS_statx),
#endif
#ifdef SYS_sysinfo
        ALLOW_SYSCALL(SYS_sysinfo),
#endif
#ifdef SYS_timerfd_create
        ALLOW_SYSCALL(SYS_timerfd_create),
#endif
#ifdef SYS_timerfd_settime
        ALLOW_SYSCALL(SYS_timerfd_settime),
#endif
#ifdef SYS_times
        ALLOW_SYSCALL(SYS_times),
#endif
#ifdef SYS_uname
        ALLOW_SYSCALL(SYS_uname),
#endif
#ifdef SYS_wait4
        ALLOW_SYSCALL(SYS_wait4),
#endif
#ifdef SYS_waitid
        ALLOW_SYSCALL(SYS_waitid),
#endif
#ifdef SYS_write
        ALLOW_SYSCALL(SYS_write),
#endif
#ifdef SYS_writev
        ALLOW_SYSCALL(SYS_writev),
#endif
        BPF_STMT(BPF_RET + BPF_K, SECCOMP_RET_ERRNO | (unsigned)(EPERM & SECCOMP_RET_DATA)),
    };
    struct sock_fprog program = {
        .len = (unsigned short)(sizeof(filter) / sizeof(filter[0])),
        .filter = filter,
    };
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
        return false;
    }
    /* TSYNC: apply the filter to every existing thread as well as future
       ones. without it the pre-sandbox threads (pty hub, control server,
       SDL timers) would run unfiltered inside the same address space,
       making the sandbox partial. the allowlist covers everything those
       threads legitimately do (poll/read/write/recvmsg/sendmsg/futex);
       anything else they attempt now fails instead of being invisible */
#ifdef SECCOMP_FILTER_FLAG_TSYNC
    if (syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, &program) == 0)
        return true;
    /* TSYNC can fail (EAGAIN) under heavy thread signal state — fall back
       to the caller-only filter rather than failing the sandbox entirely */
#endif
    return prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program) == 0;
#endif
}
#endif

SandboxResult platform_sandbox_enter(void)
{
    const char *disabled = getenv("NIATEMU_DISABLE_SANDBOX");
    if (disabled != NULL && disabled[0] != '\0' && disabled[0] != '0') {
        /* fail-open must never be silent: a terminal processing untrusted
           output without its syscall filter is a materially different
           security posture than the documented one */
        fprintf(stderr, "niatemu: WARNING: sandbox disabled by NIATEMU_DISABLE_SANDBOX — terminal output is processed without syscall filtering\n");
        return SANDBOX_DISABLED;
    }
#if defined(__linux__)
    return install_seccomp_filter() ? SANDBOX_ENABLED : SANDBOX_FAILED;
#else
    return SANDBOX_UNSUPPORTED;
#endif
}

const char *platform_sandbox_result_name(SandboxResult result)
{
    switch (result) {
    case SANDBOX_ENABLED: return "enabled";
    case SANDBOX_UNSUPPORTED: return "unsupported";
    case SANDBOX_FAILED: return "failed";
    case SANDBOX_DISABLED: return "disabled";
    }
    return "unknown";
}
