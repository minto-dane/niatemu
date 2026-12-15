#define _GNU_SOURCE
#include "platform/session_broker.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(void)
{
    /* a directly spawned (owned) pty child must be reaped by close:
       killed-but-not-waited shells used to linger as zombies under the
       ui for its whole lifetime, one per closed session */
    {
        PosixPty direct = {.master = -1, .child = -1};
        if (!posix_pty_spawn_cwd(&direct, "/bin/sh", 80, 24, NULL)) {
            fprintf(stderr, "failed to spawn direct pty\n");
            return 1;
        }
        pid_t direct_pid = direct.child;
        if (!direct.owns_child) {
            fprintf(stderr, "direct spawn did not mark child ownership\n");
            return 1;
        }
        posix_pty_close(&direct);
        if (!(kill(direct_pid, 0) < 0 && errno == ESRCH)) {
            fprintf(stderr, "direct pty child %ld not reaped after close (zombie left behind)\n",
                    (long)direct_pid);
            return 1;
        }
    }
    SessionBroker broker;
    session_broker_init(&broker);
#ifdef __linux__
    /* A new broker must not keep inherited channels (e.g. the detached
       tab's PTY) alive after the UI releases them. */
    int inherited[2];
    if (pipe(inherited) != 0) return 1;
#endif
    if (!session_broker_start(&broker, "/bin/sh")) {
        fprintf(stderr, "failed to start broker\n");
        return 1;
    }
#ifdef __linux__
    close(inherited[1]);
    struct pollfd probe = {.fd = inherited[0], .events = POLLIN};
    bool released = poll(&probe, 1, 2000) == 1 && (probe.revents & POLLHUP) != 0;
    close(inherited[0]);
    if (!released) {
        fprintf(stderr, "session broker retained an unrelated pipe\n");
        session_broker_stop(&broker);
        return 1;
    }
#endif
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
    /* the broker child itself must be reaped by stop (a zombie would
       still answer kill(pid, 0)); broker-spawned shells are the broker's
       to reap, verified indirectly by the clean stop below */
    pid_t broker_pid = broker.child;
    session_broker_stop(&broker);
    if (broker_pid <= 0 || !(kill(broker_pid, 0) < 0 && errno == ESRCH)) {
        fprintf(stderr, "session broker child %ld not reaped after stop\n", (long)broker_pid);
        return 1;
    }
    if (!found) {
        fprintf(stderr, "broker working directory output missing /tmp: %s\n", output);
        return 1;
    }
    puts("session broker reap tests passed");
    return 0;
}
