#ifndef NIATEMU_PTY_WINDOWS_H
#define NIATEMU_PTY_WINDOWS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ConPTY-backed pseudo terminal: the Windows counterpart of pty_posix.

   A pseudo terminal is two pipes and a console host: the application writes
   terminal input into one pipe, reads the shell's rendered output from the
   other, and resizes the shared console. The shell process is placed in a
   job object that dies with this object, so a crashed or killed UI cannot
   strand the shell (the Windows equivalent of the Linux PDEATHSIG and pty
   hangup chain).

   Read blocks until output arrives or the console closes; stop() may be
   called from another thread to force the console closed and unblock it. */
typedef struct WindowsPty WindowsPty;

WindowsPty *windows_pty_new(void);
/* command_line is a UTF-8 command line interpreted by the shell's own
   CreateProcess rules; working_directory may be NULL. */
bool windows_pty_spawn(WindowsPty *pty, const char *command_line,
                       uint16_t columns, uint16_t rows,
                       const char *working_directory);
/* > 0 bytes read, 0 at end of output, -1 on error. */
int windows_pty_read(WindowsPty *pty, void *buffer, size_t length);
bool windows_pty_write(WindowsPty *pty, const void *data, size_t length);
bool windows_pty_resize(WindowsPty *pty, uint16_t columns, uint16_t rows);
/* waits for the shell process to exit and reports its exit code */
bool windows_pty_wait(WindowsPty *pty, unsigned *exit_code);
/* terminates the whole job, closes the console and releases every handle;
   safe to call more than once, and from another thread while read blocks */
void windows_pty_stop(WindowsPty *pty);
void windows_pty_free(WindowsPty *pty);

#endif
