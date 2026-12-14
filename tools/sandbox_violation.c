#define _GNU_SOURCE
#include "platform/sandbox.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/syscall.h>
#include <unistd.h>

int main(void)
{
    SandboxResult result = platform_sandbox_enter();
    if (result != SANDBOX_ENABLED) {
        return 2;
    }
    puts("sandbox-entered");
    fflush(stdout);
#ifdef SYS_openat
    long fd = syscall(SYS_openat, AT_FDCWD, "/etc/passwd", O_RDONLY);
#else
    long fd = -1;
    errno = EPERM;
#endif
    if (fd >= 0) {
        puts("sandbox-failed-open-succeeded");
        return 0;
    }
    if (errno != EPERM && errno != EACCES) {
        return 44;
    }
#ifdef SYS_execve
    long exec_result = syscall(SYS_execve, "/bin/sh", NULL, NULL);
#else
    long exec_result = -1;
    errno = EPERM;
#endif
    if (exec_result >= 0 || (errno != EPERM && errno != EACCES)) {
        puts("sandbox-failed-exec-reached");
        return 45;
    }
    puts("filesystem-and-exec-blocked");
    fflush(stdout);
    /* lsan scans memory at exit using syscalls the production filter
       deliberately forbids — a seccomp-confined process must leave
       through _exit, skipping the atexit pipeline entirely. this test
       allocates nothing, so no leak checking is lost */
    _exit(43);
}
