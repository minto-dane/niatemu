#define _DEFAULT_SOURCE

#include "platform/pty_posix.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stddef.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <sys/prctl.h>

#include <pty.h>

/* bounded reap of a child this process owns: give the SIGHUP from the
   master close a brief chance to work, escalate to SIGTERM, then SIGKILL.
   ECHILD means the child is not (or is no longer) ours to reap — the
   real parent owns that duty, and waitpid must not be retried against a
   possibly recycled pid */
static void pty_reap_owned_child(pid_t child)
{
    if (child <= 0) return;
    int status = 0;
    for (int attempt = 0; attempt < 20; attempt++) {
        pid_t result = waitpid(child, &status, WNOHANG);
        if (result == child || (result < 0 && errno == ECHILD)) return;
        if (result < 0 && errno == EINTR) continue;
        if (result < 0) return;
        struct timespec delay = {.tv_sec = 0, .tv_nsec = 10000000L};
        (void)nanosleep(&delay, NULL);
    }
    (void)kill(child, SIGTERM);
    for (int attempt = 0; attempt < 20; attempt++) {
        pid_t result = waitpid(child, &status, WNOHANG);
        if (result == child || (result < 0 && errno == ECHILD)) return;
        if (result < 0 && errno == EINTR) continue;
        if (result < 0) return;
        struct timespec delay = {.tv_sec = 0, .tv_nsec = 10000000L};
        (void)nanosleep(&delay, NULL);
    }
    (void)kill(child, SIGKILL);
    for (;;) {
        pid_t result = waitpid(child, &status, 0);
        if (result == child) return;
        if (result < 0 && errno == EINTR) continue;
        return; /* ECHILD: already reaped elsewhere */
    }
}

/* ignored-signal dispositions survive exec (the session broker ignores
   SIGCHLD to auto-reap its own children — every exec'd grandchild would
   otherwise inherit that and silently change its own children's reaping
   semantics). reset before exec so the new program starts from defaults */
static void pty_child_reset_signals(void)
{
    (void)signal(SIGCHLD, SIG_DFL);
}

bool posix_pty_spawn_cwd(PosixPty *pty, const char *shell, uint16_t columns, uint16_t rows, const char *working_directory)
{
    struct winsize size = {
        .ws_col = columns,
        .ws_row = rows,
        .ws_xpixel = 0,
        .ws_ypixel = 0,
    };
    pty->master = -1;
    pty->child = -1;
    pty->owns_child = false;
    pid_t child = forkpty(&pty->master, NULL, NULL, &size);
    if (child < 0) {
        return false;
    }
    if (child == 0) {
        pty_child_reset_signals();
        setenv("TERM", "xterm-256color", 1);
        setenv("COLORTERM", "truecolor", 1);
        const char *program = shell != NULL ? shell : "/bin/sh";
        if (working_directory != NULL && working_directory[0] != '\0' && chdir(working_directory) != 0) {
            _exit(127);
        }
        /* drop every inherited descriptor: forkpty already dup2()ed the
           slave onto 0/1/2, and nothing else the terminal process holds —
           control sockets, broker connections, wake pipes, shared-memory
           fds — belongs in the user's shell, where any child process could
           read them or hold them open past their lifetime */
#ifdef __linux__
        closefrom(3);
#endif
        prctl(PR_SET_DUMPABLE, 1, 0, 0, 0);
        execlp(program, program, (char *)NULL);
        _exit(127);
    }

    (void)fcntl(pty->master, F_SETFD, FD_CLOEXEC);
    int flags = fcntl(pty->master, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(pty->master, F_SETFL, flags | O_NONBLOCK);
    }
    pty->child = child;
    pty->owns_child = true;
    return true;
}

bool posix_pty_spawn_command(PosixPty *pty, const char *command, uint16_t columns, uint16_t rows, const char *working_directory)
{
    struct winsize size = {
        .ws_col = columns,
        .ws_row = rows,
        .ws_xpixel = 0,
        .ws_ypixel = 0,
    };
    pty->master = -1;
    pty->child = -1;
    pty->owns_child = false;
    pid_t child = forkpty(&pty->master, NULL, NULL, &size);
    if (child < 0) return false;
    if (child == 0) {
        pty_child_reset_signals();
        setenv("TERM", "xterm-256color", 1);
        setenv("COLORTERM", "truecolor", 1);
        if (working_directory != NULL && working_directory[0] != '\0' && chdir(working_directory) != 0) _exit(127);
#ifdef __linux__
        closefrom(3);
#endif
        prctl(PR_SET_DUMPABLE, 1, 0, 0, 0);
        execlp("/bin/sh", "sh", "-c", command != NULL ? command : "cat", (char *)NULL);
        _exit(127);
    }
    (void)fcntl(pty->master, F_SETFD, FD_CLOEXEC);
    int flags = fcntl(pty->master, F_GETFL, 0);
    if (flags >= 0) (void)fcntl(pty->master, F_SETFL, flags | O_NONBLOCK);
    pty->child = child;
    pty->owns_child = true;
    return true;
}

bool posix_pty_spawn(PosixPty *pty, const char *shell, uint16_t columns, uint16_t rows)
{
    return posix_pty_spawn_cwd(pty, shell, columns, rows, NULL);
}

ssize_t posix_pty_read(PosixPty *pty, uint8_t *buffer, size_t capacity)
{
    return read(pty->master, buffer, capacity);
}

ssize_t posix_pty_write(PosixPty *pty, const uint8_t *buffer, size_t length)
{
    size_t written = 0;
    while (written < length) {
        ssize_t result = write(pty->master, buffer + written, length - written);
        if (result < 0) {
            if (errno == EINTR) {
                continue;
            }
            return result;
        }
        written += (size_t)result;
    }
    return (ssize_t)written;
}

void posix_pty_resize(PosixPty *pty, uint16_t columns, uint16_t rows)
{
    struct winsize size = {
        .ws_col = columns,
        .ws_row = rows,
        .ws_xpixel = 0,
        .ws_ypixel = 0,
    };
    (void)ioctl(pty->master, TIOCSWINSZ, &size);
}

bool posix_pty_child_exited(PosixPty *pty)
{
    if (pty->child <= 0) return false;
    if (!pty->owns_child) {
        /* another process is the parent (session broker / parser): it
           reaps the child, so waitpid would only ever say ECHILD and
           report "alive" forever. existence is the honest probe left */
        if (kill(pty->child, 0) == 0 || errno == EPERM) return false;
        return errno == ESRCH;
    }
    int status = 0;
    pid_t result;
    do {
        result = waitpid(pty->child, &status, WNOHANG);
    } while (result < 0 && errno == EINTR);
    if (result == pty->child) return true;
    /* ECHILD for an owned child means it was already reaped (by an
       earlier exited-check or by a parent with SA_NOCLDWAIT inside the
       broker): dead either way, and the pid must not be probed again */
    return result < 0 && errno == ECHILD;
}

void posix_pty_close(PosixPty *pty)
{
    if (pty->master >= 0) {
        close(pty->master);
        pty->master = -1;
    }
    if (pty->child > 0 && !posix_pty_child_exited(pty)) {
        kill(pty->child, SIGHUP);
    }
    if (pty->owns_child && pty->child > 0) {
        /* an owned child that is merely killed becomes a zombie under
           us until this process exits — tab close used to leak one
           defunct process per session for the window's lifetime */
        pty_reap_owned_child(pty->child);
    }
    /* not owned: the real parent (broker) reaps on exit; nothing to do,
       and waiting here would spin on ECHILD then escalate against a
       possibly recycled pid */
    if (pty->owns_child) pty->child = -1;
}
