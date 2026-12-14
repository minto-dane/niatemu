#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1

#include "platform/session_broker.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define SESSION_BROKER_MAGIC 0x41475342u
#define SESSION_BROKER_RESPONSE_MAGIC 0x41475352u

#define SESSION_BROKER_TYPE_SHELL 0u
#define SESSION_BROKER_TYPE_WINDOW 1u
#define SESSION_BROKER_TYPE_SERIAL 2u
#define SESSION_BROKER_TYPE_NOTIFY 3u
/* connect to another window's control socket; defined at file scope because
   broker_loop's parameter is itself named 'socket' */
static int connect_control_socket(const char *path)
{
    int connection = socket(AF_UNIX, SOCK_STREAM, 0);
    if (connection < 0) return -1;
    struct sockaddr_un address = {0};
    address.sun_family = AF_UNIX;
    snprintf(address.sun_path, sizeof(address.sun_path), "%s", path);
    if (connect(connection, (struct sockaddr *)&address, sizeof(address)) != 0) {
        close(connection);
        return -1;
    }
    return connection;
}

#define SESSION_BROKER_TYPE_DETACH 4u
#define SESSION_BROKER_TYPE_ADOPT 5u
/* isolated-build parser handoff: like DETACH/ADOPT but the cmsg carries two
   fds — the parser control socket and the shm memfd — instead of one pty
   master. the new window adopts the parser process wholesale; no terminal
   state is serialized or replayed at all */
#define SESSION_BROKER_TYPE_DETACH_ISO 8u
#define SESSION_BROKER_TYPE_ADOPT_ISO 9u
#define SESSION_BROKER_TYPE_PARSER 7u  /* isolated terminal: spawn niatemu-parser, pass back shm+control fds */
#define SESSION_BROKER_TYPE_ENUMERATE 6u

typedef struct SessionBrokerRequest {
    uint32_t magic;
    uint16_t columns;
    uint16_t rows;
    uint16_t type;
    uint16_t reserved;
    char working_directory[512];
    char command[512];
} SessionBrokerRequest;

typedef struct SessionBrokerResponse {
    uint32_t magic;
    int32_t status;
    int32_t child;
} SessionBrokerResponse;

static bool write_all(int fd, const void *bytes, size_t length)
{
    const uint8_t *position = bytes;
    while (length != 0) {
        ssize_t written = write(fd, position, length);
        if (written < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        position += (size_t)written;
        length -= (size_t)written;
    }
    return true;
}

static bool read_all(int fd, void *bytes, size_t length)
{
    uint8_t *position = bytes;
    while (length != 0) {
        ssize_t count = read(fd, position, length);
        if (count < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (count == 0) return false;
        position += (size_t)count;
        length -= (size_t)count;
    }
    return true;
}

static bool send_fds2(int socket, int fd, int fd2, void *bytes, size_t length)
{
    char control[CMSG_SPACE(2 * sizeof(int))];
    struct iovec iov = {.iov_base = bytes, .iov_len = length};
    struct msghdr message;
    memset(&message, 0, sizeof(message));
    message.msg_iov = &iov;
    message.msg_iovlen = 1;
    message.msg_control = control;
    message.msg_controllen = sizeof(control);
    struct cmsghdr *header = CMSG_FIRSTHDR(&message);
    header->cmsg_level = SOL_SOCKET;
    header->cmsg_type = SCM_RIGHTS;
    header->cmsg_len = CMSG_LEN(2 * sizeof(int));
    {
        const int fds[2] = {fd, fd2};
        memcpy(CMSG_DATA(header), fds, sizeof(fds));
    }
    ssize_t sent;
    do {
        sent = sendmsg(socket, &message, 0);
    } while (sent < 0 && errno == EINTR);
    return sent == (ssize_t)length;
}

static bool send_fd(int socket, int fd, void *bytes, size_t length)
{
    char control[CMSG_SPACE(sizeof(int))];
    struct iovec iov = {.iov_base = bytes, .iov_len = length};
    struct msghdr message;
    memset(&message, 0, sizeof(message));
    message.msg_iov = &iov;
    message.msg_iovlen = 1;
    message.msg_control = control;
    message.msg_controllen = sizeof(control);
    struct cmsghdr *header = CMSG_FIRSTHDR(&message);
    header->cmsg_level = SOL_SOCKET;
    header->cmsg_type = SCM_RIGHTS;
    header->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(header), &fd, sizeof(fd));
    ssize_t sent;
    do {
        sent = sendmsg(socket, &message, 0);
    } while (sent < 0 && errno == EINTR);
    return sent == (ssize_t)length;
}

static bool receive_fd(int socket, int *fd, void *bytes, size_t length)
{
    char control[CMSG_SPACE(sizeof(int))];
    struct iovec iov = {.iov_base = bytes, .iov_len = length};
    struct msghdr message;
    memset(&message, 0, sizeof(message));
    message.msg_iov = &iov;
    message.msg_iovlen = 1;
    message.msg_control = control;
    message.msg_controllen = sizeof(control);
    ssize_t received;
    do {
        #ifdef MSG_CMSG_CLOEXEC
        received = recvmsg(socket, &message, MSG_CMSG_CLOEXEC);
#else
        received = recvmsg(socket, &message, 0);
#endif
    } while (received < 0 && errno == EINTR);
    if (received != (ssize_t)length) return false;
    struct cmsghdr *header = CMSG_FIRSTHDR(&message);
    if (header == NULL || header->cmsg_level != SOL_SOCKET || header->cmsg_type != SCM_RIGHTS ||
        header->cmsg_len < CMSG_LEN(sizeof(int))) {
        return false;
    }
    memcpy(fd, CMSG_DATA(header), sizeof(int));
    return *fd >= 0;
}


static speed_t serial_baud_constant(unsigned baud)
{
    switch (baud) {
    case 9600: return B9600;
    case 19200: return B19200;
    case 38400: return B38400;
    case 57600: return B57600;
    case 115200: return B115200;
#ifdef B230400
    case 230400: return B230400;
#endif
#ifdef B460800
    case 460800: return B460800;
#endif
#ifdef B921600
    case 921600: return B921600;
#endif
    default: return B115200;
    }
}

static int serial_open_device(const char *spec)
{
    char path[256];
    unsigned baud = 115200;
    const char *colon = strrchr(spec, ':');
    size_t path_length = colon != NULL ? (size_t)(colon - spec) : strlen(spec);
    if (path_length == 0 || path_length >= sizeof(path)) return -1;
    memcpy(path, spec, path_length);
    path[path_length] = '\0';
    if (colon != NULL) {
        unsigned parsed = 0;
        bool digits = false;
        for (const char *cursor = colon + 1; *cursor != '\0'; cursor++) {
            if (*cursor < '0' || *cursor > '9') return -1;
            digits = true;
            parsed = parsed * 10u + (unsigned)(*cursor - '0');
            if (parsed > 4000000u) return -1;
        }
        if (digits) baud = parsed;
    }
    /* only character device paths that plausibly denote serial adapters —
       a broker request arrives over a socket any same-uid process can
       reach, so an unconstrained open() here would be a confused-deputy
       file access primitive (the audit's S-1 class) */
    static const char *const allowed[] = {
        "/dev/ttyS", "/dev/ttyUSB", "/dev/ttyACM", "/dev/ttyAMA", "/dev/serial/by-",
    };
    bool permitted = false;
    for (size_t i = 0; i < sizeof(allowed) / sizeof(allowed[0]); i++) {
        size_t prefix = strlen(allowed[i]);
        if (strncmp(path, allowed[i], prefix) == 0 && path[prefix] != '\0') {
            permitted = true;
            break;
        }
    }
    if (!permitted || strstr(path, "..") != NULL) return -1;
    int fd = open(path, O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (fd < 0) return -1;
    struct termios settings;
    if (tcgetattr(fd, &settings) != 0) {
        close(fd);
        return -1;
    }
    cfmakeraw(&settings);
    speed_t speed = serial_baud_constant(baud);
    settings.c_cflag |= (tcflag_t)(CLOCAL | CREAD);
    (void)cfsetispeed(&settings, speed);
    (void)cfsetospeed(&settings, speed);
    if (tcsetattr(fd, TCSANOW, &settings) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static bool read_request_maybe_fd(int socket, SessionBrokerRequest *request, int *fd_out, int *fd2_out)
{
    char control[CMSG_SPACE(2 * sizeof(int))];
    struct iovec iov = {.iov_base = request, .iov_len = sizeof(*request)};
    struct msghdr message;
    memset(&message, 0, sizeof(message));
    message.msg_iov = &iov;
    message.msg_iovlen = 1;
    message.msg_control = control;
    message.msg_controllen = sizeof(control);
    ssize_t received;
    do {
        #ifdef MSG_CMSG_CLOEXEC
        received = recvmsg(socket, &message, MSG_CMSG_CLOEXEC);
#else
        received = recvmsg(socket, &message, 0);
#endif
    } while (received < 0 && errno == EINTR);
    if (received != (ssize_t)sizeof(*request)) return false;
    if ((message.msg_flags & MSG_CTRUNC) != 0) {
        /* ancillary data was truncated — the fd set is incomplete and any
           fd the kernel did deliver must not leak into the broker. a peer
           sending more than two fds is malformed (or malicious); drop the
           whole request rather than guess at framing */
        struct cmsghdr *trunc = CMSG_FIRSTHDR(&message);
        if (trunc != NULL && trunc->cmsg_level == SOL_SOCKET && trunc->cmsg_type == SCM_RIGHTS) {
            size_t delivered = (trunc->cmsg_len - CMSG_LEN(0)) / sizeof(int);
            for (size_t scan = 0; scan < delivered && scan < 2; scan++) {
                int leaked;
                memcpy(&leaked, (char *)CMSG_DATA(trunc) + scan * sizeof(int), sizeof(int));
                close(leaked);
            }
        }
        return false;
    }
    *fd_out = -1;
    if (fd2_out != NULL) *fd2_out = -1;
    struct cmsghdr *header = CMSG_FIRSTHDR(&message);
    if (header != NULL && header->cmsg_level == SOL_SOCKET && header->cmsg_type == SCM_RIGHTS &&
        header->cmsg_len >= CMSG_LEN(sizeof(int))) {
        memcpy(fd_out, CMSG_DATA(header), sizeof(int));
        if (fd2_out != NULL && header->cmsg_len >= CMSG_LEN(2 * sizeof(int))) {
            memcpy(fd2_out, (char *)CMSG_DATA(header) + sizeof(int), sizeof(int));
        }
    }
    return true;
}

static void broker_loop(int socket, const char *shell)
{
    /* the broker forks window/shell children and never waitpid()s them —
       without SA_NOCLDWAIT they accumulate as zombies for the broker's
       lifetime (the audit's S-9) */
    struct sigaction reap = {0};
    reap.sa_handler = SIG_IGN;
    reap.sa_flags = SA_NOCLDWAIT;
    (void)sigaction(SIGCHLD, &reap, NULL);
    /* window spawning must only ever re-exec niatemu itself. the socket is
       reachable by any same-uid process, and the terminal-side client is a
       seccomp-confined process for which this broker is the only exec
       primitive — validating the target here keeps a compromised terminal
       from turning the broker into an arbitrary binary launcher */
    char self_exe[256] = "";
    ssize_t self_len = readlink("/proc/self/exe", self_exe, sizeof(self_exe) - 1u);
    if (self_len > 0) self_exe[self_len] = '\0';
    for (;;) {
        SessionBrokerRequest request;
        int passed_fd = -1;
        int passed_fd2 = -1;
        if (!read_request_maybe_fd(socket, &request, &passed_fd, &passed_fd2)) break;
        if (request.magic != SESSION_BROKER_MAGIC) {
            if (passed_fd >= 0) close(passed_fd);
            if (passed_fd2 >= 0) close(passed_fd2);
            continue;
        }
        request.working_directory[sizeof(request.working_directory) - 1u] = '\0';
        request.command[sizeof(request.command) - 1u] = '\0';
        if (request.type == SESSION_BROKER_TYPE_ENUMERATE) {
            /* list other live windows: the sandboxed terminal process cannot
               connect() to their control sockets, so the broker performs the
               scan and queries on its behalf. reply: response struct then a
               length-prefixed blob of "<socket>\\t<label>\\n" lines */
            SessionBrokerResponse response = {
                .magic = SESSION_BROKER_RESPONSE_MAGIC,
                .status = -1,
                .child = -1,
            };
            char *listing = malloc(8192);
            size_t used = 0;
            if (listing != NULL) {
                listing[0] = '\0';
                uid_t uid = getuid();
                const char *runtime = getenv("XDG_RUNTIME_DIR");
                char directory[160];
                if (runtime != NULL && runtime[0] == '/') {
                    snprintf(directory, sizeof(directory), "%s/niatemu", runtime);
                } else {
                    snprintf(directory, sizeof(directory), "/tmp/niatemu-%u", (unsigned)uid);
                }
                DIR *dir = opendir(directory);
                if (dir != NULL) {
                    struct dirent *entry;
                    while ((entry = readdir(dir)) != NULL && used < 7000) {
                        if (strncmp(entry->d_name, "control-", 8) != 0) continue;
                        /* request.working_directory carries the caller's own
                           socket name so it can be excluded */
                        if (strcmp(entry->d_name, request.working_directory) == 0) continue;
                        char path[256];
                        if (strlen(directory) + 1u + strlen(entry->d_name) >= sizeof(path)) continue;
                        snprintf(path, sizeof(path), "%s/%s", directory, entry->d_name);
                        int connection = connect_control_socket(path);
                        if (connection < 0) continue;
                        ssize_t written = 0;
                        while (written < 2) {
                            static const char query_cmd[2] = {'Q', '\n'};
                            ssize_t w = write(connection, query_cmd + written, (size_t)(2 - written));
                            if (w <= 0) break;
                            written += w;
                        }
                        if (written < 2) {
                            close(connection);
                            continue;
                        }
                        struct pollfd ready = {.fd = connection, .events = POLLIN, .revents = 0};
                        char state[1024];
                        ssize_t got = -1;
                        if (poll(&ready, 1, 300) > 0) {
                            got = read(connection, state, sizeof(state) - 1u);
                        }
                        close(connection);
                        if (got <= 0) continue;
                        state[got] = '\0';
                        char label[96] = "";
                        char *tab_line = strstr(state, "tab ");
                        if (tab_line != NULL) {
                            char *hex = strchr(tab_line + 4, ' ');
                            if (hex != NULL && hex[1] != ' ' && hex[1] != '\0') {
                                size_t out = 0;
                                const char *cursor = hex + 1;
                                while (cursor[0] != '\0' && cursor[1] != '\0' && cursor[0] != ' ' &&
                                       cursor[0] != '\n' && out + 1u < sizeof(label)) {
                                    unsigned value = 0;
                                    if (sscanf(cursor, "%2x", &value) == 1) {
                                        label[out++] = (char)value;
                                    } else break;
                                    cursor += 2;
                                }
                                label[out] = '\0';
                            }
                        }
                        if (label[0] == '\0') {
                            snprintf(label, sizeof(label), "window %s", entry->d_name + 8);
                        }
                        int line = snprintf(listing + used, 8192 - used, "%s\t%s\n", path, label);
                        if (line > 0) used += (size_t)line;
                    }
                    closedir(dir);
                }
                response.status = 0;
                response.child = (int32_t)used;
            }
            (void)write_all(socket, &response, sizeof(response));
            if (listing != NULL) {
                if (used != 0) (void)write_all(socket, listing, used);
                free(listing);
            }
            continue;
        }
        if (request.type == SESSION_BROKER_TYPE_DETACH || request.type == SESSION_BROKER_TYPE_ADOPT ||
            request.type == SESSION_BROKER_TYPE_DETACH_ISO || request.type == SESSION_BROKER_TYPE_ADOPT_ISO) {
            /* spawn a new window adopting an existing PTY master fd. The
               sandboxed terminal process cannot create files, so the tab
               state blob travels inline after the request and the broker
               writes the handoff file itself. */
            SessionBrokerResponse response = {
                .magic = SESSION_BROKER_RESPONSE_MAGIC,
                .status = -1,
                .child = -1,
            };
            uint32_t blob_length = 0;
            bool length_read = read_all(socket, &blob_length, sizeof(blob_length));
            if (!length_read) {
                if (passed_fd >= 0) close(passed_fd);
                if (passed_fd2 >= 0) close(passed_fd2);
                break;
            }
            if (blob_length == 0 || blob_length > (4u << 20)) {
                /* there is no resynchronization point after a garbage length —
                   the peer is malformed; continuing would desync every later
                   request on this connection */
                if (passed_fd >= 0) close(passed_fd);
                if (passed_fd2 >= 0) close(passed_fd2);
                break;
            }
            char *blob = malloc(blob_length);
            if (blob == NULL) {
                /* allocation failure must not desync the stream: consume and
                   discard the payload before rejecting */
                char discard[4096];
                uint32_t left = blob_length;
                while (left != 0) {
                    size_t chunk = left < sizeof(discard) ? left : sizeof(discard);
                    if (!read_all(socket, discard, chunk)) break;
                    left -= (uint32_t)chunk;
                }
                if (passed_fd >= 0) close(passed_fd);
                if (passed_fd2 >= 0) close(passed_fd2);
                continue;
            }
            if (!read_all(socket, blob, blob_length)) {
                free(blob);
                blob = NULL;
            }
            /* the adopted window process is itself sandboxed (no open()), so
               the state blob cannot be a file it must open; it travels in an
               anonymous memfd inherited alongside the master fd */
            int state_fd = -1;
            if (blob != NULL) {
                state_fd = memfd_create("niatemu-detach", 0);
                if (state_fd >= 0) {
                    if (!write_all(state_fd, blob, blob_length)) {
                        close(state_fd);
                        state_fd = -1;
                    } else {
                        (void)lseek(state_fd, 0, SEEK_SET);
                    }
                }
                free(blob);
            }
            if (passed_fd >= 0 && state_fd >= 0 && passed_fd2 >= 0 &&
                request.type == SESSION_BROKER_TYPE_ADOPT_ISO) {
                /* migrate an isolated tab into an existing window: forward the
                   control socket, the state memfd and the shm memfd — the target
                   adopts the parser process wholesale */
                if (request.working_directory[0] != '\0') {
                    int target = connect_control_socket(request.working_directory);
                    if (target >= 0) {
                        {
                            static char adopt_frame = 'A';
                            char control_buf[CMSG_SPACE(3 * sizeof(int))];
                            struct iovec iov = {.iov_base = &adopt_frame, .iov_len = 1};
                            struct msghdr message = {0};
                            message.msg_iov = &iov;
                            message.msg_iovlen = 1;
                            message.msg_control = control_buf;
                            message.msg_controllen = sizeof(control_buf);
                            struct cmsghdr *header = CMSG_FIRSTHDR(&message);
                            header->cmsg_level = SOL_SOCKET;
                            header->cmsg_type = SCM_RIGHTS;
                            header->cmsg_len = CMSG_LEN(3 * sizeof(int));
                            {
                                const int fds[3] = {passed_fd, state_fd, passed_fd2};
                                memcpy(CMSG_DATA(header), fds, sizeof(fds));
                            }
                            ssize_t sent = sendmsg(target, &message, 0);
                            if (sent == 1) {
                                response.status = 0;
                                response.child = 0;
                            }
                        }
                        close(target);
                    }
                }
                if (passed_fd >= 0) close(passed_fd);
                if (passed_fd2 >= 0) close(passed_fd2);
                if (state_fd >= 0) close(state_fd);
                (void)write_all(socket, &response, sizeof(response));
                continue;
            }
            if (passed_fd >= 0 && state_fd >= 0 && request.type == SESSION_BROKER_TYPE_ADOPT) {
                /* migrate into an existing window: forward the master fd and
                   the state memfd to the target's control socket */
                if (request.working_directory[0] != '\0') {
                    int target = connect_control_socket(request.working_directory);
                    if (target >= 0) {
                        {
                            static char adopt_frame = 'A';
                            char control_buf[CMSG_SPACE(2 * sizeof(int))];
                            struct iovec iov = {.iov_base = &adopt_frame, .iov_len = 1};
                            struct msghdr message = {0};
                            message.msg_iov = &iov;
                            message.msg_iovlen = 1;
                            message.msg_control = control_buf;
                            message.msg_controllen = sizeof(control_buf);
                            struct cmsghdr *header = CMSG_FIRSTHDR(&message);
                            header->cmsg_level = SOL_SOCKET;
                            header->cmsg_type = SCM_RIGHTS;
                            header->cmsg_len = CMSG_LEN(2 * sizeof(int));
                            {
                                const int fds[2] = {passed_fd, state_fd};
                                memcpy(CMSG_DATA(header), fds, sizeof(fds));
                            }
                            ssize_t sent = sendmsg(target, &message, 0);
                            if (sent == 1) {
                                response.status = 0;
                                response.child = 0;
                            }
                        }
                        close(target);
                    }
                }
                if (passed_fd >= 0) close(passed_fd);
                if (state_fd >= 0) close(state_fd);
                (void)write_all(socket, &response, sizeof(response));
                continue;
            }
            bool iso_detach = request.type == SESSION_BROKER_TYPE_DETACH_ISO;
            if (passed_fd >= 0 && state_fd >= 0 && (!iso_detach || passed_fd2 >= 0) &&
                request.command[0] != '\0' &&
                self_exe[0] != '\0' && strcmp(request.command, self_exe) == 0) {
                pid_t detach_child = fork();
                if (detach_child == 0) {
                    if (passed_fd != 245) {
                        (void)dup2(passed_fd, 245);
                    } else {
                        (void)fcntl(245, F_SETFD, 0);
                    }
                    if (state_fd != 246) {
                        (void)dup2(state_fd, 246);
                    } else {
                        (void)fcntl(246, F_SETFD, 0);
                    }
                    if (iso_detach) {
                        if (passed_fd2 != 247) {
                            (void)dup2(passed_fd2, 247);
                        } else {
                            (void)fcntl(247, F_SETFD, 0);
                        }
                        execl(request.command, request.command, "--adopt-fd=245",
                              "--adopt-state-fd=246", "--adopt-shm-fd=247", (char *)NULL);
                    }
                    execl(request.command, request.command, "--adopt-fd=245",
                          "--adopt-state-fd=246", (char *)NULL);
                    _exit(127);
                }
                if (detach_child > 0) {
                    response.status = 0;
                    response.child = (int32_t)detach_child;
                }
            }
            if (state_fd >= 0) close(state_fd);
            if (passed_fd >= 0) close(passed_fd);
            if (passed_fd2 >= 0) close(passed_fd2);
            (void)write_all(socket, &response, sizeof(response));
            continue;
        }
        if (passed_fd >= 0) {
            close(passed_fd);
            passed_fd = -1;
        }
        if (request.type == SESSION_BROKER_TYPE_WINDOW) {
            SessionBrokerResponse response = {
                .magic = SESSION_BROKER_RESPONSE_MAGIC,
                .status = -1,
                .child = -1,
            };
            if (request.command[0] != '\0' && self_exe[0] != '\0' &&
                strcmp(request.command, self_exe) == 0) {
                pid_t window_child = fork();
                if (window_child == 0) {
                    execl(request.command, request.command, (char *)NULL);
                    _exit(127);
                }
                if (window_child > 0) {
                    response.status = 0;
                    response.child = (int32_t)window_child;
                }
            }
            (void)write_all(socket, &response, sizeof(response));
            continue;
        }
        if (request.type == SESSION_BROKER_TYPE_NOTIFY) {
            SessionBrokerResponse response = {
                .magic = SESSION_BROKER_RESPONSE_MAGIC,
                .status = -1,
                .child = -1,
            };
            if (request.command[0] != '\0') {
                /* notification daemons render the body as markup — escape
                   ampersands and angle brackets so application-controlled
                   text cannot fabricate links or formatting (the daemon then
                   displays exactly the literal characters) */
                char escaped[sizeof(request.command) * 2u];
                size_t out = 0;
                for (size_t in = 0; request.command[in] != '\0' && out + 6u < sizeof(escaped); in++) {
                    char ch = request.command[in];
                    if (ch == '&') {
                        memcpy(escaped + out, "&amp;", 5);
                        out += 5;
                    } else if (ch == '<') {
                        memcpy(escaped + out, "&lt;", 4);
                        out += 4;
                    } else if (ch == '>') {
                        memcpy(escaped + out, "&gt;", 4);
                        out += 4;
                    } else {
                        escaped[out++] = ch;
                    }
                }
                escaped[out] = '\0';
                pid_t notify_child = fork();
                if (notify_child == 0) {
                    execlp("gdbus", "gdbus", "call", "--session",
                           "--dest", "org.freedesktop.Notifications",
                           "--object-path", "/org/freedesktop/Notifications",
                           "--method", "org.freedesktop.Notifications.Notify",
                           "niatemu", "0", "", "niatemu", escaped,
                           "[]", "{}", "5000", (char *)NULL);
                    _exit(127);
                }
                if (notify_child > 0) {
                    response.status = 0;
                    response.child = (int32_t)notify_child;
                }
            }
            (void)write_all(socket, &response, sizeof(response));
            continue;
        }
        if (request.type == SESSION_BROKER_TYPE_SERIAL) {
            int serial_fd = serial_open_device(request.command);
            SessionBrokerResponse response = {
                .magic = SESSION_BROKER_RESPONSE_MAGIC,
                .status = serial_fd >= 0 ? 0 : -1,
                .child = -1,
            };
            if (serial_fd < 0) {
                (void)write_all(socket, &response, sizeof(response));
                continue;
            }
            bool delivered = send_fd(socket, serial_fd, &response, sizeof(response));
            close(serial_fd);
            (void)delivered;
            continue;
        }
        if (request.type == SESSION_BROKER_TYPE_PARSER) {
            /* isolated terminal architecture: the ui process is seccomp-
               confined and cannot fork, so parser processes are spawned
               here. the parser binary is always the sibling of our own
               exe — the path is never attacker-influenced */
            SessionBrokerResponse response = {
                .magic = SESSION_BROKER_RESPONSE_MAGIC,
                .status = -1,
                .child = -1,
            };
            int shm_fd = memfd_create("niatemu-iso", 0);
            int pair[2] = {-1, -1};
            char exe_path[4096];
            ssize_t exe_len = readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1);
            bool have_path = false;
            if (exe_len > 0) {
                exe_path[exe_len] = '\0';
                char *slash = strrchr(exe_path, '/');
                if (slash != NULL) {
                    strcpy(slash + 1, "niatemu-parser");
                    if (access(exe_path, X_OK) == 0) have_path = true;
                }
            }
            if (shm_fd < 0 || !have_path ||
                socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair) != 0) {
                if (shm_fd >= 0) close(shm_fd);
                (void)write_all(socket, &response, sizeof(response));
                continue;
            }
            pid_t child = fork();
            if (child == 0) {
                /* close the ui end of the control socket BEFORE exec: the
                   forked child inherits every broker fd, and keeping pair[0]
                   open here means the channel never sees EOF when the ui
                   dies — the parser would hold its own lifeline open and
                   leak as an orphan forever */
                close(pair[0]);
                char cfd[16], sfd[16], cols[8], rws[8];
                snprintf(cfd, sizeof(cfd), "%d", pair[1]);
                snprintf(sfd, sizeof(sfd), "%d", shm_fd);
                snprintf(cols, sizeof(cols), "%u", (unsigned)request.columns);
                snprintf(rws, sizeof(rws), "%u", (unsigned)request.rows);
                (void)fcntl(pair[1], F_SETFD, 0);
                (void)fcntl(shm_fd, F_SETFD, 0);
                execl(exe_path, exe_path, cfd, sfd, cols, rws,
                      request.command, request.working_directory, (char *)NULL);
                _exit(127);
            }
            close(pair[1]);
            if (child < 0) {
                close(pair[0]);
                close(shm_fd);
                (void)write_all(socket, &response, sizeof(response));
                continue;
            }
            response.status = 0;
            response.child = (int32_t)child;
            /* both fds travel in one ancillary message: control first, shm
               second — the client adopts them exactly as if it had forked
               the parser itself */
            char control_buf[CMSG_SPACE(sizeof(int) * 2)];
            struct iovec iov = {.iov_base = &response, .iov_len = sizeof(response)};
            struct msghdr message;
            memset(&message, 0, sizeof(message));
            message.msg_iov = &iov;
            message.msg_iovlen = 1;
            message.msg_control = control_buf;
            message.msg_controllen = sizeof(control_buf);
            struct cmsghdr *cmsg = CMSG_FIRSTHDR(&message);
            cmsg->cmsg_level = SOL_SOCKET;
            cmsg->cmsg_type = SCM_RIGHTS;
            cmsg->cmsg_len = CMSG_LEN(sizeof(int) * 2);
            int fds[2] = {pair[0], shm_fd};
            memcpy(CMSG_DATA(cmsg), fds, sizeof(fds));
            ssize_t sent;
            do {
                sent = sendmsg(socket, &message, 0);
            } while (sent < 0 && errno == EINTR);
            close(pair[0]);
            close(shm_fd);
            if (sent != (ssize_t)sizeof(response)) {
                if (kill(child, 0) == 0) kill(child, SIGHUP);
            }
            continue;
        }
        if (request.columns == 0 || request.rows == 0) continue;

        PosixPty pty = {.master = -1, .child = -1};
        bool spawned = request.command[0] != '\0'
            ? posix_pty_spawn_command(&pty, request.command, request.columns, request.rows, request.working_directory)
            : posix_pty_spawn_cwd(&pty, shell, request.columns, request.rows, request.working_directory);
        SessionBrokerResponse response = {
            .magic = SESSION_BROKER_RESPONSE_MAGIC,
            .status = spawned ? 0 : -1,
            .child = spawned ? (int32_t)pty.child : -1,
        };
        if (!spawned) {
            (void)write_all(socket, &response, sizeof(response));
            continue;
        }
        bool delivered = send_fd(socket, pty.master, &response, sizeof(response));
        close(pty.master);
        if (!delivered) {
            if (!posix_pty_child_exited(&pty)) kill(pty.child, SIGHUP);
        }
    }
    _exit(0);
}

void session_broker_init(SessionBroker *broker)
{
    broker->socket = -1;
    broker->child = -1;
}

bool session_broker_start(SessionBroker *broker, const char *shell)
{
    int pair[2];
#ifdef SOCK_CLOEXEC
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0) return false;
#else
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) return false;
#endif
    (void)fcntl(pair[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(pair[1], F_SETFD, FD_CLOEXEC);
    pid_t child = fork();
    if (child < 0) {
        close(pair[0]);
        close(pair[1]);
        return false;
    }
    if (child == 0) {
        close(pair[0]);
        broker_loop(pair[1], shell);
    }
    close(pair[1]);
    broker->socket = pair[0];
    broker->child = child;
    return true;
}

static bool session_broker_spawn_internal(SessionBroker *broker, PosixPty *pty, uint16_t columns, uint16_t rows, const char *working_directory, const char *command)
{
    if (broker->socket < 0) return false;
    SessionBrokerRequest request = {
        .magic = SESSION_BROKER_MAGIC,
        .columns = columns,
        .rows = rows,
    };
    if (working_directory != NULL) {
        size_t length = strlen(working_directory);
        if (length >= sizeof(request.working_directory)) return false;
        memcpy(request.working_directory, working_directory, length + 1u);
    }
    if (command != NULL) {
        size_t length = strlen(command);
        if (length >= sizeof(request.command)) return false;
        memcpy(request.command, command, length + 1u);
    }
    if (!write_all(broker->socket, &request, sizeof(request))) return false;
    SessionBrokerResponse response;
    int master = -1;
    if (!receive_fd(broker->socket, &master, &response, sizeof(response)) ||
        response.magic != SESSION_BROKER_RESPONSE_MAGIC || response.status != 0) {
        if (master >= 0) close(master);
        return false;
    }
    pty->master = master;
    pty->child = (pid_t)response.child;
    return true;
}

bool session_broker_spawn_cwd(SessionBroker *broker, PosixPty *pty, uint16_t columns, uint16_t rows, const char *working_directory)
{
    return session_broker_spawn_internal(broker, pty, columns, rows, working_directory, NULL);
}

bool session_broker_spawn_command(SessionBroker *broker, PosixPty *pty, uint16_t columns, uint16_t rows, const char *working_directory, const char *command)
{
    return session_broker_spawn_internal(broker, pty, columns, rows, working_directory, command);
}

bool session_broker_spawn_serial(SessionBroker *broker, PosixPty *pty, uint16_t columns, uint16_t rows, const char *spec)
{
    (void)columns;
    (void)rows;
    if (broker->socket < 0 || spec == NULL || spec[0] == '\0') return false;
    SessionBrokerRequest request;
    memset(&request, 0, sizeof(request));
    request.magic = SESSION_BROKER_MAGIC;
    request.type = SESSION_BROKER_TYPE_SERIAL;
    request.columns = columns;
    request.rows = rows;
    size_t length = strlen(spec);
    if (length >= sizeof(request.command)) return false;
    memcpy(request.command, spec, length + 1u);
    if (!write_all(broker->socket, &request, sizeof(request))) return false;
    SessionBrokerResponse response;
    int fd = -1;
    if (!receive_fd(broker->socket, &fd, &response, sizeof(response)) ||
        response.magic != SESSION_BROKER_RESPONSE_MAGIC || response.status != 0) {
        return false;
    }
    pty->master = fd;
    pty->child = -1;
    int flags = fcntl(pty->master, F_GETFL, 0);
    if (flags >= 0) (void)fcntl(pty->master, F_SETFL, flags | O_NONBLOCK);
    return true;
}

bool session_broker_notify(SessionBroker *broker, const char *text)
{
    if (broker == NULL || broker->socket < 0 || text == NULL) return false;
    SessionBrokerRequest request = {
        .magic = SESSION_BROKER_MAGIC,
        .columns = 0,
        .rows = 0,
        .type = SESSION_BROKER_TYPE_NOTIFY,
        .reserved = 0,
        .working_directory = {0},
        .command = {0},
    };
    snprintf(request.command, sizeof(request.command), "%s", text);
    if (!write_all(broker->socket, &request, sizeof(request))) return false;
    SessionBrokerResponse response;
    if (!read_all(broker->socket, &response, sizeof(response))) return false;
    return response.magic == SESSION_BROKER_RESPONSE_MAGIC && response.status == 0;
}

/* enumerate other live windows through the broker; returns the number of
   entries written into the caller arrays (up to capacity) */
unsigned session_broker_enumerate_windows(SessionBroker *broker, const char *self_socket_name,
                                          char sockets[][256], char labels[][96], unsigned capacity)
{
    if (broker->socket < 0 || capacity == 0) return 0;
    SessionBrokerRequest request = {
        .magic = SESSION_BROKER_MAGIC,
        .columns = 0,
        .rows = 0,
        .type = SESSION_BROKER_TYPE_ENUMERATE,
    };
    if (self_socket_name != NULL) {
        snprintf(request.working_directory, sizeof(request.working_directory), "%s", self_socket_name);
    }
    if (!write_all(broker->socket, &request, sizeof(request))) return 0;
    SessionBrokerResponse response;
    if (!read_all(broker->socket, &response, sizeof(response)) ||
        response.magic != SESSION_BROKER_RESPONSE_MAGIC || response.status != 0 ||
        response.child < 0) {
        return 0;
    }
    size_t blob_length = (size_t)response.child;
    if (blob_length == 0) return 0;
    if (blob_length > 8192) blob_length = 8192;
    char blob[8193];
    if (!read_all(broker->socket, blob, blob_length)) return 0;
    blob[blob_length] = '\0';
    unsigned count = 0;
    char *cursor = blob;
    while (*cursor != '\0' && count < capacity) {
        char *newline = strchr(cursor, '\n');
        if (newline == NULL) break;
        *newline = '\0';
        char *tab = strchr(cursor, '\t');
        if (tab != NULL) {
            *tab = '\0';
            size_t socket_length = strlen(cursor);
            size_t label_length = strlen(tab + 1);
            if (socket_length < 256 && label_length < 96) {
                memcpy(sockets[count], cursor, socket_length + 1u);
                memcpy(labels[count], tab + 1, label_length + 1u);
                count++;
            }
        }
        cursor = newline + 1;
    }
    return count;
}

bool session_broker_spawn_detached_window_iso(SessionBroker *broker, const char *executable_path,
                                              const char *state_blob, size_t state_length,
                                              int control_fd, int shm_fd)
{
    if (broker->socket < 0 || executable_path == NULL || state_blob == NULL ||
        state_length == 0 || state_length > (4u << 20) || control_fd < 0 || shm_fd < 0) return false;
    SessionBrokerRequest request = {
        .magic = SESSION_BROKER_MAGIC,
        .columns = 0,
        .rows = 0,
        .type = SESSION_BROKER_TYPE_DETACH_ISO,
    };
    size_t exe_length = strlen(executable_path);
    if (exe_length == 0 || exe_length >= sizeof(request.command)) return false;
    memcpy(request.command, executable_path, exe_length + 1u);
    int dup_control = dup(control_fd);
    int dup_shm = dup(shm_fd);
    if (dup_control < 0 || dup_shm < 0) {
        if (dup_control >= 0) close(dup_control);
        if (dup_shm >= 0) close(dup_shm);
        return false;
    }
    if (!send_fds2(broker->socket, dup_control, dup_shm, &request, sizeof(request))) {
        close(dup_control);
        close(dup_shm);
        return false;
    }
    close(dup_control);
    close(dup_shm);
    uint32_t blob_length = (uint32_t)state_length;
    if (!write_all(broker->socket, &blob_length, sizeof(blob_length)) ||
        !write_all(broker->socket, state_blob, state_length)) {
        return false;
    }
    SessionBrokerResponse response;
    if (!read_all(broker->socket, &response, sizeof(response)) ||
        response.magic != SESSION_BROKER_RESPONSE_MAGIC) {
        return false;
    }
    return response.status == 0;
}

bool session_broker_adopt_into_window_iso(SessionBroker *broker, const char *target_socket,
                                          const char *state_blob, size_t state_length,
                                          int control_fd, int shm_fd)
{
    if (broker->socket < 0 || target_socket == NULL || state_blob == NULL ||
        state_length == 0 || state_length > (4u << 20) || control_fd < 0 || shm_fd < 0) return false;
    SessionBrokerRequest request = {
        .magic = SESSION_BROKER_MAGIC,
        .columns = 0,
        .rows = 0,
        .type = SESSION_BROKER_TYPE_ADOPT_ISO,
    };
    size_t path_length = strlen(target_socket);
    if (path_length == 0 || path_length >= sizeof(request.working_directory)) return false;
    memcpy(request.working_directory, target_socket, path_length + 1u);
    int dup_control = dup(control_fd);
    int dup_shm = dup(shm_fd);
    if (dup_control < 0 || dup_shm < 0) {
        if (dup_control >= 0) close(dup_control);
        if (dup_shm >= 0) close(dup_shm);
        return false;
    }
    if (!send_fds2(broker->socket, dup_control, dup_shm, &request, sizeof(request))) {
        close(dup_control);
        close(dup_shm);
        return false;
    }
    close(dup_control);
    close(dup_shm);
    uint32_t blob_length = (uint32_t)state_length;
    if (!write_all(broker->socket, &blob_length, sizeof(blob_length)) ||
        !write_all(broker->socket, state_blob, state_length)) {
        return false;
    }
    SessionBrokerResponse response;
    if (!read_all(broker->socket, &response, sizeof(response)) ||
        response.magic != SESSION_BROKER_RESPONSE_MAGIC) {
        return false;
    }
    return response.status == 0;
}

bool session_broker_adopt_into_window(SessionBroker *broker, const char *target_socket,
                                      const char *state_blob, size_t state_length, int master_fd)
{
    if (broker->socket < 0 || target_socket == NULL || state_blob == NULL ||
        state_length == 0 || state_length > (4u << 20) || master_fd < 0) return false;
    SessionBrokerRequest request = {
        .magic = SESSION_BROKER_MAGIC,
        .columns = 0,
        .rows = 0,
        .type = SESSION_BROKER_TYPE_ADOPT,
    };
    size_t path_length = strlen(target_socket);
    if (path_length == 0 || path_length >= sizeof(request.working_directory)) return false;
    memcpy(request.working_directory, target_socket, path_length + 1u);
    request.command[0] = 'x';
    int dup_fd = dup(master_fd);
    if (dup_fd < 0) return false;
    if (!send_fd(broker->socket, dup_fd, &request, sizeof(request))) {
        close(dup_fd);
        return false;
    }
    close(dup_fd);
    uint32_t blob_length = (uint32_t)state_length;
    if (!write_all(broker->socket, &blob_length, sizeof(blob_length)) ||
        !write_all(broker->socket, state_blob, state_length)) {
        return false;
    }
    SessionBrokerResponse response;
    if (!read_all(broker->socket, &response, sizeof(response)) ||
        response.magic != SESSION_BROKER_RESPONSE_MAGIC) {
        return false;
    }
    return response.status == 0;
}

bool session_broker_spawn_detached_window(SessionBroker *broker, const char *executable_path,
                                          const char *state_blob, size_t state_length, int master_fd)
{
    if (broker->socket < 0 || executable_path == NULL || state_blob == NULL ||
        state_length == 0 || state_length > (4u << 20) || master_fd < 0) return false;
    SessionBrokerRequest request = {
        .magic = SESSION_BROKER_MAGIC,
        .columns = 0,
        .rows = 0,
        .type = SESSION_BROKER_TYPE_DETACH,
    };
    size_t exe_length = strlen(executable_path);
    if (exe_length == 0 || exe_length >= sizeof(request.command)) return false;
    memcpy(request.command, executable_path, exe_length + 1u);
    /* the fd travels with the request via SCM_RIGHTS; the broker duplicates
       it into the new window process, so the master never closes in between */
    int dup_fd = dup(master_fd);
    if (dup_fd < 0) return false;
    if (!send_fd(broker->socket, dup_fd, &request, sizeof(request))) {
        close(dup_fd);
        return false;
    }
    close(dup_fd);
    uint32_t blob_length = (uint32_t)state_length;
    if (!write_all(broker->socket, &blob_length, sizeof(blob_length)) ||
        !write_all(broker->socket, state_blob, state_length)) {
        return false;
    }
    SessionBrokerResponse response;
    if (!read_all(broker->socket, &response, sizeof(response)) ||
        response.magic != SESSION_BROKER_RESPONSE_MAGIC) {
        return false;
    }
    return response.status == 0;
}

bool session_broker_spawn_window(SessionBroker *broker, const char *executable_path)
{
    if (broker->socket < 0 || executable_path == NULL) return false;
    SessionBrokerRequest request = {
        .magic = SESSION_BROKER_MAGIC,
        .columns = 0,
        .rows = 0,
        .type = SESSION_BROKER_TYPE_WINDOW,
    };
    size_t length = strlen(executable_path);
    if (length == 0 || length >= sizeof(request.command)) return false;
    memcpy(request.command, executable_path, length + 1u);
    if (!write_all(broker->socket, &request, sizeof(request))) return false;
    SessionBrokerResponse response;
    if (!read_all(broker->socket, &response, sizeof(response)) ||
        response.magic != SESSION_BROKER_RESPONSE_MAGIC) {
        return false;
    }
    return response.status == 0;
}

bool session_broker_spawn(SessionBroker *broker, PosixPty *pty, uint16_t columns, uint16_t rows)
{
    return session_broker_spawn_cwd(broker, pty, columns, rows, NULL);
}

void session_broker_stop(SessionBroker *broker)
{
    if (broker->socket >= 0) {
        close(broker->socket);
        broker->socket = -1;
    }
    if (broker->child > 0) {
        int status;
        for (int attempt = 0; attempt < 20; attempt++) {
            pid_t result = waitpid(broker->child, &status, WNOHANG);
            if (result == broker->child || result < 0) break;
            struct timespec delay = {.tv_sec = 0, .tv_nsec = 10000000};
            (void)nanosleep(&delay, NULL);
        }
        if (waitpid(broker->child, &status, WNOHANG) == 0) {
            kill(broker->child, SIGTERM);
            (void)waitpid(broker->child, &status, 0);
        }
        broker->child = -1;
    }
}

bool session_broker_spawn_parser(SessionBroker *broker, uint16_t columns, uint16_t rows,
                                 const char *working_directory, const char *command,
                                 int *control_fd_out, int *shm_fd_out, pid_t *child_out)
{
    if (broker->socket < 0) return false;
    SessionBrokerRequest request = {
        .magic = SESSION_BROKER_MAGIC,
        .columns = columns,
        .rows = rows,
        .type = SESSION_BROKER_TYPE_PARSER,
    };
    if (working_directory != NULL) {
        size_t length = strlen(working_directory);
        if (length >= sizeof(request.working_directory)) return false;
        memcpy(request.working_directory, working_directory, length + 1u);
    }
    if (command != NULL) {
        size_t length = strlen(command);
        if (length >= sizeof(request.command)) return false;
        memcpy(request.command, command, length + 1u);
    }
    if (!write_all(broker->socket, &request, sizeof(request))) {return false; }
    /* receive the response with two fds in one ancillary message */
    char control[CMSG_SPACE(sizeof(int) * 2)];
    SessionBrokerResponse response;
    struct iovec iov = {.iov_base = &response, .iov_len = sizeof(response)};
    struct msghdr message;
    memset(&message, 0, sizeof(message));
    message.msg_iov = &iov;
    message.msg_iovlen = 1;
    message.msg_control = control;
    message.msg_controllen = sizeof(control);
    ssize_t received;
    do {
        received = recvmsg(broker->socket, &message, MSG_CMSG_CLOEXEC);
    } while (received < 0 && errno == EINTR);
    if (received != (ssize_t)sizeof(response) ||
        response.magic != SESSION_BROKER_RESPONSE_MAGIC || response.status != 0) {
        return false;
    }
    struct cmsghdr *cmsg = CMSG_FIRSTHDR(&message);
    if (cmsg == NULL || cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS ||
        cmsg->cmsg_len < CMSG_LEN(sizeof(int) * 2)) {
        return false;
    }
    int fds[2];
    memcpy(fds, CMSG_DATA(cmsg), sizeof(fds));
    *control_fd_out = fds[0];
    *shm_fd_out = fds[1];
    *child_out = (pid_t)response.child;
    return true;
}
