#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "platform/control_server.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

static bool make_nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

static void close_connection(int fd)
{
    if (fd >= 0) (void)close(fd);
}

static void sanitize_and_submit(ControlServer *server, const uint8_t *bytes, size_t length)
{
    if (length == 0 || length >= CONTROL_COMMAND_CAPACITY) return;
    uint8_t command[CONTROL_COMMAND_CAPACITY];
    size_t out = 0;
    if (bytes[0] == 'T') {
        command[out++] = 'T';
        bool colon = false;
        bool at = false;
        for (size_t index = 1; index < length && out + 1u < sizeof(command); index++) {
            uint8_t byte = bytes[index];
            if ((byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'f') ||
                (byte >= 'A' && byte <= 'F') || (byte == ':' && !colon) || (byte == '@' && !at)) {
                if (byte == ':') colon = true;
                if (byte == '@') at = true;
                command[out++] = byte;
            }
        }
    } else if (bytes[0] == 'F' && length > 1) {
        command[out++] = 'F';
        for (size_t index = 1; index < length && out + 1u < sizeof(command) && bytes[index] >= '0' && bytes[index] <= '9'; index++) {
            command[out++] = bytes[index];
        }
        if (out == 1) return;
    } else if (bytes[0] == 'N' || bytes[0] == 'C' || bytes[0] == '>' || bytes[0] == '<' ||
               bytes[0] == 'V' || bytes[0] == 'H' || bytes[0] == 'P') {
        command[out++] = bytes[0];
    } else {
        return;
    }
    command[out++] = '\n';
    ssize_t written = write(server->pipefd[CONTROL_PIPE_WRITE_END], command, out);
    (void)written;
    if (server->wake_callback != NULL) server->wake_callback(server->wake_opaque);
}

static void *control_server_main(void *argument)
{
    ControlServer *server = argument;
    while (atomic_load_explicit(&server->running, memory_order_acquire)) {
        struct pollfd descriptor = {.fd = server->listener, .events = POLLIN, .revents = 0};
        int result = poll(&descriptor, 1, 200);
        if (result < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (result == 0 || (descriptor.revents & POLLIN) == 0) continue;
        #ifdef __linux__
        int connection = accept4(server->listener, NULL, NULL, SOCK_CLOEXEC);
#else
        int connection = accept(server->listener, NULL, NULL);
        if (connection >= 0) (void)fcntl(connection, F_SETFD, FD_CLOEXEC);
#endif
        if (connection < 0) continue;

        /* a same-uid client that connects and then drips bytes slowly must
           not pin the server thread: bound every blocking read on the
           connection. 2s matches the first-byte poll below */
        {
            struct timeval receive_timeout = {.tv_sec = 2, .tv_usec = 0};
            (void)setsockopt(connection, SOL_SOCKET, SO_RCVTIMEO,
                             &receive_timeout, sizeof(receive_timeout));
        }

        /* the first byte decides the framing: 'A' is a binary adopt request
           whose two SCM_RIGHTS descriptors (pty master, state memfd) must be
           received with recvmsg; everything else is the text protocol */
        uint8_t first = 0;
        struct pollfd early = {.fd = connection, .events = POLLIN, .revents = 0};
        if (poll(&early, 1, 2000) > 0 && (early.revents & POLLIN) != 0) {
            char control_buf[128];
            struct iovec iov = {.iov_base = &first, .iov_len = 1};
            struct msghdr message = {0};
            message.msg_iov = &iov;
            message.msg_iovlen = 1;
            message.msg_control = control_buf;
            message.msg_controllen = sizeof(control_buf);
            #ifdef MSG_CMSG_CLOEXEC
            ssize_t received = recvmsg(connection, &message, MSG_CMSG_CLOEXEC);
#else
            ssize_t received = recvmsg(connection, &message, 0);
#endif
            int passed[3] = {-1, -1, -1};
            unsigned found = 0;
            if (received > 0) {
                for (struct cmsghdr *header = CMSG_FIRSTHDR(&message);
                     header != NULL;
                     header = CMSG_NXTHDR(&message, header)) {
                    if (header->cmsg_level != SOL_SOCKET || header->cmsg_type != SCM_RIGHTS) continue;
                    unsigned count = (unsigned)((header->cmsg_len - CMSG_LEN(0)) / sizeof(int));
                    for (unsigned i = 0; i < count; i++) {
                        int fd;
                        memcpy(&fd, CMSG_DATA(header) + i * sizeof(int), sizeof(fd));
                        if (first == 'A' && found < 3 && (message.msg_flags & MSG_CTRUNC) == 0)
                            passed[found++] = fd;
                        else
                            close(fd);
                    }
                }
            }
            if (received == 1 && first == 'A') {
                /* the master fd must actually be a terminal — adopting an
                   arbitrary fd would let a same-uid process feed controlled
                   bytes into the terminal parser through a channel that was
                   never a pty (the audit's S-8). isolated builds instead pass
                   the parser control socket plus the shm memfd as a third fd:
                   the socket must really be a unix-domain socketpair end */
                /* isatty() cannot answer here: it is tcgetattr(TCGETS) under
                   the hood, and the sandboxed ioctl filter only permits the
                   winsize ioctls — so isatty always fails in this process and
                   every adoption was silently rejected (the drag-merge tab
                   loss). TIOCGWINSZ is an equally strict terminal test — it
                   succeeds on pty masters and fails with ENOTTY on anything
                   else — and it is inside the sandbox allowlist */
                struct winsize probe_ws;
                bool legacy_valid = found == 2 && passed[0] >= 0 && passed[1] >= 0 &&
                                    ioctl(passed[0], TIOCGWINSZ, &probe_ws) == 0;
                bool iso_valid = false;
                if (found == 3 && passed[0] >= 0 && passed[1] >= 0 && passed[2] >= 0) {
                    struct stat st;
                    int socktype = 0;
                    socklen_t optlen = sizeof(socktype);
                    iso_valid = fstat(passed[0], &st) == 0 && S_ISSOCK(st.st_mode) &&
                                getsockopt(passed[0], SOL_SOCKET, SO_TYPE, &socktype, &optlen) == 0 &&
                                socktype == SOCK_SEQPACKET &&
                                fstat(passed[2], &st) == 0 && S_ISREG(st.st_mode);
                }
                if (getenv("NIATEMU_DEBUG_DRAG") != NULL) {
                    fprintf(stderr, "control server: adopt frame found=%u legacy=%d iso=%d p0=%d p1=%d isatty=%d\n",
                            found, (int)legacy_valid, (int)iso_valid, passed[0], passed[1],
                            passed[0] >= 0 ? isatty(passed[0]) : -1);
                }
#ifdef NIATEMU_ISOLATED
                bool compatible = iso_valid;
#else
                bool compatible = legacy_valid;
#endif
                if (compatible) {
                    char forward[96];
                    int length_out = iso_valid
                        ? snprintf(forward, sizeof(forward), "A%d:%d:%d\n", passed[0], passed[1], passed[2])
                        : snprintf(forward, sizeof(forward), "A%d:%d\n", passed[0], passed[1]);
                    if (length_out > 0 && (size_t)length_out < sizeof(forward)) {
                        ssize_t written = write(server->pipefd[CONTROL_PIPE_WRITE_END], forward, (size_t)length_out);
                        if (getenv("NIATEMU_DEBUG_DRAG") != NULL)
                            fprintf(stderr, "control server: forwarded len=%zd\n", written);
                        if (written == length_out) {
                            found = 0; /* ownership moved to the UI */
                            if (server->wake_callback != NULL) server->wake_callback(server->wake_opaque);
                        }
                    }
                }
                for (unsigned i = 0; i < found; i++) close(passed[i]);
                close_connection(connection);
                continue;
            }
        }
        uint8_t input[CONTROL_COMMAND_CAPACITY];
        size_t length = 0;
        bool newline = false;
        if (first != 0 && first != 'A') {
            input[length++] = first;
        }
        while (length + 1u < sizeof(input)) {
            /* a slow same-uid client must not stall the single control
               thread forever — bound each read */
            struct pollfd readiness = {.fd = connection, .events = POLLIN, .revents = 0};
            if (poll(&readiness, 1, 2000) <= 0) break;
            ssize_t count = read(connection, input + length, sizeof(input) - 1u - length);

            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) break;
            length += (size_t)count;
            if (memchr(input, '\n', length) != NULL) {
                newline = true;
                break;
            }
        }
        if (!newline && length == 0) {
            close_connection(connection);
            continue;
        }
        uint8_t *end = memchr(input, '\n', length);
        size_t command_length = end != NULL ? (size_t)(end - input) : length;
        while (command_length != 0 && input[command_length - 1u] == '\r') command_length--;
        if (command_length == 1u && input[0] == 'Q') {
            char state[CONTROL_STATE_CAPACITY];
            size_t state_length;
            (void)pthread_mutex_lock(&server->state_mutex);
            state_length = strlen(server->state);
            if (state_length >= sizeof(state)) state_length = sizeof(state) - 1u;
            memcpy(state, server->state, state_length);
            state[state_length] = '\0';
            (void)pthread_mutex_unlock(&server->state_mutex);
            size_t offset = 0;
            while (offset < state_length) {
                ssize_t written = write(connection, state + offset, state_length - offset);
                if (written < 0 && errno == EINTR) continue;
                if (written <= 0) break;
                offset += (size_t)written;
            }
        } else if (server->allow_commands) {
            sanitize_and_submit(server, input, command_length);
        }
        close_connection(connection);
    }
    return NULL;
}

static void sweep_stale_sockets(const char *directory)
{
    DIR *dir = opendir(directory);
    if (dir == NULL) return;
    struct dirent *entry;
    char path[192];
    while ((entry = readdir(dir)) != NULL) {
        const char *name = entry->d_name;
        size_t length = strlen(name);
        if (length < 13 || strncmp(name, "control-", 8) != 0 ||
            strcmp(name + length - 5, ".sock") != 0) continue;
        int length_needed = snprintf(path, sizeof(path), "%s/%s", directory, name);
        if (length_needed < 0 || (size_t)length_needed >= sizeof(path)) continue;
        /* the socket name embeds the owning pid; a connect probe cannot
           distinguish a stale socket from one whose owner is alive but has
           not started listening yet (startup race), so decide liveness from
           the pid instead and only unlink sockets whose owner is gone. */
        char *end = NULL;
        long owner = strtol(name + 8, &end, 10);
        if (end == name + 8 || owner <= 0) continue;
        if (kill((pid_t)owner, 0) != 0 && errno == ESRCH) {
            unlink(path);
        }
    }
    closedir(dir);
}

static bool secure_control_directory(char directory[128])
{
    uid_t uid = getuid();
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    if (runtime != NULL && runtime[0] == '/') {
        int length = snprintf(directory, 128, "%s/niatemu", runtime);
        if (length < 0 || (size_t)length >= 128) return false;
    } else {
        int length = snprintf(directory, 128, "/tmp/niatemu-%u", (unsigned)uid);
        if (length < 0 || (size_t)length >= 128) return false;
    }
    if (mkdir(directory, 0700) != 0 && errno != EEXIST) return false;
    struct stat status;
    if (lstat(directory, &status) != 0 || !S_ISDIR(status.st_mode) || status.st_uid != uid ||
        (status.st_mode & 077) != 0) {
        (void)chmod(directory, 0700);
        if (lstat(directory, &status) != 0 || !S_ISDIR(status.st_mode) || status.st_uid != uid ||
            (status.st_mode & 077) != 0) return false;
    }
    return true;
}

bool control_server_start(ControlServer *server, const char *explicit_socket_path, bool allow_commands)
{
    memset(server, 0, sizeof(*server));
    server->allow_commands = allow_commands;
    server->listener = -1;
    server->pipefd[0] = -1;
    server->pipefd[1] = -1;
    atomic_init(&server->running, false);
    (void)pthread_mutex_init(&server->state_mutex, NULL);
    snprintf(server->state, sizeof(server->state), "version 1\ntabs 0 0\n");

    char directory[128];
    if (!secure_control_directory(directory)) return false;
    sweep_stale_sockets(directory);
    if (explicit_socket_path != NULL && explicit_socket_path[0] != '\0' &&
        strchr(explicit_socket_path, '/') == NULL) {
        int length = snprintf(server->socket_path, sizeof(server->socket_path), "%s/%s",
                              directory, explicit_socket_path);
        if (length < 0 || (size_t)length >= sizeof(server->socket_path)) return false;
    } else if (explicit_socket_path != NULL && explicit_socket_path[0] != '\0') {
        return false;
    } else {
        int length = snprintf(server->socket_path, sizeof(server->socket_path), "%s/control-%ld.sock",
                              directory, (long)getpid());
        if (length < 0 || (size_t)length >= sizeof(server->socket_path)) return false;
    }
    #ifdef SOCK_CLOEXEC
    if (socketpair(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0, server->pipefd) != 0) return false;
#else
    if (socketpair(AF_UNIX, SOCK_DGRAM, 0, server->pipefd) != 0) return false;
    (void)fcntl(server->pipefd[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(server->pipefd[1], F_SETFD, FD_CLOEXEC);
#endif
    if (!make_nonblocking(server->pipefd[0]) || !make_nonblocking(server->pipefd[1])) goto failure;
    server->listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (server->listener < 0) goto failure;
    struct sockaddr_un address;
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    if (strlen(server->socket_path) >= sizeof(address.sun_path)) goto failure;
    snprintf(address.sun_path, sizeof(address.sun_path), "%s", server->socket_path);
    (void)unlink(server->socket_path);
    if (bind(server->listener, (struct sockaddr *)&address, sizeof(address)) != 0) goto failure;
    if (chmod(server->socket_path, 0600) != 0) goto failure;
    if (listen(server->listener, 8) != 0) goto failure;
    atomic_store_explicit(&server->running, true, memory_order_release);
    if (pthread_create(&server->thread, NULL, control_server_main, server) != 0) {
        atomic_store_explicit(&server->running, false, memory_order_release);
        goto failure;
    }
    return true;

failure:
    close_connection(server->listener);
    close_connection(server->pipefd[0]);
    close_connection(server->pipefd[1]);
    server->listener = -1;
    server->pipefd[0] = -1;
    server->pipefd[1] = -1;
    return false;
}

void control_server_stop(ControlServer *server)
{
    if (server->listener < 0) return;
    atomic_store_explicit(&server->running, false, memory_order_release);
    (void)pthread_join(server->thread, NULL);
    close_connection(server->listener);
    close_connection(server->pipefd[0]);
    close_connection(server->pipefd[1]);
    if (server->socket_path[0] != '\0') (void)unlink(server->socket_path);
    (void)pthread_mutex_destroy(&server->state_mutex);
    server->listener = -1;
    server->pipefd[0] = -1;
    server->pipefd[1] = -1;
}

int control_server_command_fd(const ControlServer *server)
{
    return server->pipefd[CONTROL_PIPE_READ_END];
}

void control_server_set_wake_callback(ControlServer *server, void (*callback)(void *), void *opaque)
{
    if (server == NULL) return;
    server->wake_callback = callback;
    server->wake_opaque = opaque;
}

void control_server_publish_state(ControlServer *server, const char *state)
{
    if (server == NULL || state == NULL) return;
    size_t length = strlen(state);
    if (length >= CONTROL_STATE_CAPACITY) length = CONTROL_STATE_CAPACITY - 1u;
    (void)pthread_mutex_lock(&server->state_mutex);
    memcpy(server->state, state, length);
    server->state[length] = '\0';
    (void)pthread_mutex_unlock(&server->state_mutex);
}
