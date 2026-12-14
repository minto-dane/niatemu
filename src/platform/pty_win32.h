#ifndef NIATEMU_PTY_WIN32_H
#define NIATEMU_PTY_WIN32_H

#include <stdbool.h>
#include <stdint.h>

/* ssize_t does not exist on windows — the shared interface speaks it, so
   supply the minimal compatible definition for the win32 backend surface */
#ifdef _WIN32
#include <basetsd.h>
typedef SSIZE_T ssize_t;
#else
#include <sys/types.h>
#endif

typedef struct Win32Pty Win32Pty;

bool win32_pty_supported(void);
bool win32_pty_spawn(Win32Pty *pty, const char *shell, uint16_t columns, uint16_t rows);
bool win32_pty_spawn_cwd(Win32Pty *pty, const char *shell, uint16_t columns, uint16_t rows, const char *working_directory);
bool win32_pty_spawn_command(Win32Pty *pty, const char *command, uint16_t columns, uint16_t rows, const char *working_directory);
ssize_t win32_pty_read(Win32Pty *pty, uint8_t *buffer, size_t capacity);
ssize_t win32_pty_write(Win32Pty *pty, const uint8_t *buffer, size_t length);
void win32_pty_resize(Win32Pty *pty, uint16_t columns, uint16_t rows);
bool win32_pty_child_exited(Win32Pty *pty);
void win32_pty_close(Win32Pty *pty);

#endif
