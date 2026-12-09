#include "platform/session_broker.h"

#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(void)
{
    SessionBroker broker;
    session_broker_init(&broker);
    if (!session_broker_start(&broker, "/bin/sh")) {
        fprintf(stderr, "failed to start broker\n");
        return 1;
    }
    PosixPty pty = {.master = -1, .child = -1};
    if (!session_broker_spawn(&broker, &pty, 80, 24)) {
        fprintf(stderr, "failed to spawn broker session\n");
        session_broker_stop(&broker);
        return 1;
    }
    const char command[] = "printf broker-ok\\n;exit\n";
    if (posix_pty_write(&pty, (const uint8_t *)command, sizeof(command) - 1u) < 0) {
        fprintf(stderr, "failed to write broker session\n");
        posix_pty_close(&pty);
        session_broker_stop(&broker);
        return 1;
    }
    char output[4096];
    size_t used = 0;
    bool found = false;
    for (int attempt = 0; attempt < 100 && !found; attempt++) {
        struct pollfd descriptor = {.fd = pty.master, .events = POLLIN, .revents = 0};
        if (poll(&descriptor, 1, 50) > 0 && (descriptor.revents & POLLIN) != 0) {
            ssize_t count = posix_pty_read(&pty, (uint8_t *)output + used, sizeof(output) - used - 1u);
            if (count > 0) used += (size_t)count;
            output[used] = '\0';
            found = strstr(output, "broker-ok") != NULL;
        }
    }
    posix_pty_close(&pty);
    if (!found) {
        fprintf(stderr, "broker session output missing marker: %s\n", output);
        session_broker_stop(&broker);
        return 1;
    }

    pty = (PosixPty){.master = -1, .child = -1};
    if (!session_broker_spawn_cwd(&broker, &pty, 80, 24, "/tmp")) {
        fprintf(stderr, "failed to spawn broker session with working directory\n");
        session_broker_stop(&broker);
        return 1;
    }
    const char pwd_command[] = "pwd;exit\n";
    (void)posix_pty_write(&pty, (const uint8_t *)pwd_command, sizeof(pwd_command) - 1u);
    used = 0;
    output[0] = '\0';
    found = false;
    for (int attempt = 0; attempt < 100 && !found; attempt++) {
        struct pollfd descriptor = {.fd = pty.master, .events = POLLIN, .revents = 0};
        if (poll(&descriptor, 1, 50) > 0 && (descriptor.revents & POLLIN) != 0) {
            ssize_t count = posix_pty_read(&pty, (uint8_t *)output + used, sizeof(output) - used - 1u);
            if (count > 0) used += (size_t)count;
            output[used] = '\0';
            found = strstr(output, "/tmp") != NULL;
        }
    }
    posix_pty_close(&pty);
    session_broker_stop(&broker);
    if (!found) {
        fprintf(stderr, "broker working directory output missing /tmp: %s\n", output);
        return 1;
    }
    return 0;
}
