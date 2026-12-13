#define _DEFAULT_SOURCE

#include "platform/pty_posix.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stddef.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <sys/prctl.h>

#if defined(__FreeBSD__)
#include <libutil.h>
#else
#include <pty.h>
#endif

bool posix_pty_spawn_cwd(PosixPty *pty, const char *shell, uint16_t columns, uint16_t rows, const char *working_directory)
{
    struct winsize size = {
        .ws_col = columns,
        .ws_row = rows,
        .ws_xpixel = 0,
        .ws_ypixel = 0,
    };
    pty->master = -1;
    pid_t child = forkpty(&pty->master, NULL, NULL, &size);
    if (child < 0) {
        return false;
    }
    if (child == 0) {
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
    pid_t child = forkpty(&pty->master, NULL, NULL, &size);
    if (child < 0) return false;
    if (child == 0) {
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
    int status = 0;
    pid_t result = waitpid(pty->child, &status, WNOHANG);
    return result == pty->child;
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
}
