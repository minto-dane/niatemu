#ifndef NIATEMU_PTY_POSIX_H
#define NIATEMU_PTY_POSIX_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

typedef struct PosixPty {
    int master;
    pid_t child;
    /* true only when this process forked the child itself (direct spawn).
       broker-spawned shells and adopted parsers belong to another parent:
       that parent reaps them, and waitpid() here would fail with ECHILD —
       posix_pty_close must never block on, or escalate against, a pid it
       does not own (the pid may already have been recycled) */
    bool owns_child;
} PosixPty;

bool posix_pty_spawn(PosixPty *pty, const char *shell, uint16_t columns, uint16_t rows);
bool posix_pty_spawn_cwd(PosixPty *pty, const char *shell, uint16_t columns, uint16_t rows, const char *working_directory);
bool posix_pty_spawn_command(PosixPty *pty, const char *command, uint16_t columns, uint16_t rows, const char *working_directory);
ssize_t posix_pty_read(PosixPty *pty, uint8_t *buffer, size_t capacity);
ssize_t posix_pty_write(PosixPty *pty, const uint8_t *buffer, size_t length);
void posix_pty_resize(PosixPty *pty, uint16_t columns, uint16_t rows);
bool posix_pty_child_exited(PosixPty *pty);
void posix_pty_close(PosixPty *pty);

#endif
