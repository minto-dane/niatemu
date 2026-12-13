#ifndef NIATEMU_CONTROL_SERVER_H
#define NIATEMU_CONTROL_SERVER_H

#include <stdatomic.h>
#include <stdbool.h>
#include <pthread.h>

#define CONTROL_COMMAND_CAPACITY 640
#define CONTROL_STATE_CAPACITY 4096
#define CONTROL_PIPE_READ_END 0
#define CONTROL_PIPE_WRITE_END 1

typedef struct ControlServer {
    int listener;
    int pipefd[2];
    pthread_t thread;
    atomic_bool running;
    pthread_mutex_t state_mutex;
    char state[CONTROL_STATE_CAPACITY];
    char socket_path[256];
    bool allow_commands;
    /* invoked from the server thread after a command is queued so the
       consumer's event loop wakes instead of noticing only when unrelated
       events happen to arrive */
    void (*wake_callback)(void *opaque);
    void *wake_opaque;
} ControlServer;

bool control_server_start(ControlServer *server, const char *explicit_socket_path, bool allow_commands);
void control_server_stop(ControlServer *server);
int control_server_command_fd(const ControlServer *server);
void control_server_set_wake_callback(ControlServer *server, void (*callback)(void *), void *opaque);
void control_server_publish_state(ControlServer *server, const char *state);

#endif
