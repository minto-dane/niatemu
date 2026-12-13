#ifndef NIATEMU_PLATFORM_SESSION_BROKER_H
#define NIATEMU_PLATFORM_SESSION_BROKER_H

#include "platform/pty_posix.h"

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>

typedef struct SessionBroker {
    int socket;
    pid_t child;
} SessionBroker;

void session_broker_init(SessionBroker *broker);
bool session_broker_start(SessionBroker *broker, const char *shell);
bool session_broker_spawn(SessionBroker *broker, PosixPty *pty, uint16_t columns, uint16_t rows);
bool session_broker_spawn_cwd(SessionBroker *broker, PosixPty *pty, uint16_t columns, uint16_t rows, const char *working_directory);
/* isolated terminal: ask the broker to spawn a parser process; the control
   and shm fds are passed back. returns false when the broker is unavailable */
bool session_broker_spawn_parser(SessionBroker *broker, uint16_t columns, uint16_t rows,
                                 const char *working_directory, const char *command,
                                 int *control_fd_out, int *shm_fd_out, pid_t *child_out);
bool session_broker_spawn_command(SessionBroker *broker, PosixPty *pty, uint16_t columns, uint16_t rows, const char *working_directory, const char *command);
bool session_broker_spawn_serial(SessionBroker *broker, PosixPty *pty, uint16_t columns, uint16_t rows, const char *spec);
bool session_broker_spawn_window(SessionBroker *broker, const char *executable_path);
unsigned session_broker_enumerate_windows(SessionBroker *broker, const char *self_socket_name,
                                          char sockets[][256], char labels[][96], unsigned capacity);
bool session_broker_spawn_detached_window_iso(SessionBroker *broker, const char *executable_path,
                                              const char *state_blob, size_t state_length,
                                              int control_fd, int shm_fd);
bool session_broker_adopt_into_window_iso(SessionBroker *broker, const char *target_socket,
                                          const char *state_blob, size_t state_length,
                                          int control_fd, int shm_fd);
bool session_broker_adopt_into_window(SessionBroker *broker, const char *target_socket,
                                      const char *state_blob, size_t state_length, int master_fd);
bool session_broker_spawn_detached_window(SessionBroker *broker, const char *executable_path,
                                          const char *state_blob, size_t state_length, int master_fd);
bool session_broker_notify(SessionBroker *broker, const char *text);
void session_broker_stop(SessionBroker *broker);

#endif
