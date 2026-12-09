#ifndef AEGIS_CONTROL_SERVER_H
#define AEGIS_CONTROL_SERVER_H

#include <stdatomic.h>
#include <stdbool.h>
#include <pthread.h>

#define CONTROL_COMMAND_CAPACITY 640
#define CONTROL_PIPE_READ_END 0
#define CONTROL_PIPE_WRITE_END 1

typedef struct ControlServer {
    int listener;
    int pipefd[2];
    pthread_t thread;
    atomic_bool running;
    char socket_path[256];
} ControlServer;

bool control_server_start(ControlServer *server, const char *explicit_socket_path);
void control_server_stop(ControlServer *server);
int control_server_command_fd(const ControlServer *server);

#endif
