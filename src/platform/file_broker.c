#define _POSIX_C_SOURCE 200809L

#include "platform/file_broker.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static bool read_exact(int fd, uint8_t *bytes, size_t length)
{
    size_t done = 0;
    while (done < length) {
        ssize_t count = read(fd, bytes + done, length - done);
        if (count == 0) return false;
        if (count < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        done += (size_t)count;
    }
    return true;
}

static bool write_exact(int fd, const uint8_t *bytes, size_t length)
{
    size_t done = 0;
    while (done < length) {
        ssize_t count = write(fd, bytes + done, length - done);
        if (count < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        done += (size_t)count;
    }
    return true;
}

static bool valid_path(const char *path, size_t length)
{
    if (length == 0 || length > FILE_BROKER_MAX_PATH || path[0] != '/') {
        return false;
    }
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)path[i];
        if (c < 0x20u || c == 0x7fu) {
            return false;
        }
    }
    return true;
}

static void broker_loop(int request_fd, int response_fd)
{
    struct sigaction action = {0};
    action.sa_handler = SIG_DFL;
    action.sa_flags = SA_NOCLDWAIT;
    (void)sigaction(SIGCHLD, &action, NULL);

    for (;;) {
        uint8_t raw_length[2];
        if (!read_exact(request_fd, raw_length, 2)) {
            return;
        }
        size_t length = (size_t)raw_length[0] | ((size_t)raw_length[1] << 8);
        char path[FILE_BROKER_MAX_PATH + 1u];
        if (length > FILE_BROKER_MAX_PATH) {
            return;
        }
        if (!read_exact(request_fd, (uint8_t *)path, length)) {
            return;
        }
        path[length] = '\0';

        uint8_t size_header[4] = {0, 0, 0, 0};
        if (!valid_path(path, length)) {
            (void)write_exact(response_fd, size_header, 4);
            continue;
        }
        int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (fd < 0) {
            (void)write_exact(response_fd, size_header, 4);
            continue;
        }
        /* stream the file through in chunks, capping at FILE_BROKER_MAX_BYTES */
        size_t total = 0;
        uint8_t chunk[65536];
        /* first pass: measure then send header then contents is racy for
         * changing files; instead buffer progressively: send size first
         * requires knowing it. use fstat size capped — regular files only. */
        struct stat st;
        memset(&st, 0, sizeof(st));
        if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
            (uintmax_t)st.st_size > FILE_BROKER_MAX_BYTES) {
            (void)close(fd);
            (void)write_exact(response_fd, size_header, 4);
            continue;
        }
        total = (size_t)st.st_size;
        size_header[0] = (uint8_t)(total & 0xffu);
        size_header[1] = (uint8_t)((total >> 8) & 0xffu);
        size_header[2] = (uint8_t)((total >> 16) & 0xffu);
        size_header[3] = (uint8_t)((total >> 24) & 0xffu);
        if (!write_exact(response_fd, size_header, 4)) {
            (void)close(fd);
            return;
        }
        size_t remaining = total;
        bool ok = true;
        while (remaining != 0) {
            size_t want = remaining < sizeof(chunk) ? remaining : sizeof(chunk);
            ssize_t got = read(fd, chunk, want);
            if (got <= 0) {
                if (got < 0 && errno == EINTR) continue;
                ok = false;
                break;
            }
            if (!write_exact(response_fd, chunk, (size_t)got)) {
                ok = false;
                break;
            }
            remaining -= (size_t)got;
        }
        (void)close(fd);
        if (!ok) {
            return;
        }
    }
}

void file_broker_init(FileBroker *broker)
{
    broker->request_fd = -1;
    broker->response_fd = -1;
    broker->child = -1;
}

bool file_broker_start(FileBroker *broker)
{
    int request_fds[2];
    int response_fds[2];
    if (pipe(request_fds) != 0) {
        return false;
    }
    if (pipe(response_fds) != 0) {
        (void)close(request_fds[0]);
        (void)close(request_fds[1]);
        return false;
    }
    (void)signal(SIGPIPE, SIG_IGN);
    pid_t child = fork();
    if (child < 0) {
        (void)close(request_fds[0]);
        (void)close(request_fds[1]);
        (void)close(response_fds[0]);
        (void)close(response_fds[1]);
        return false;
    }
    if (child == 0) {
        (void)close(request_fds[1]);
        (void)close(response_fds[0]);
        broker_loop(request_fds[0], response_fds[1]);
        _exit(0);
    }
    (void)close(request_fds[0]);
    (void)close(response_fds[1]);
    broker->request_fd = request_fds[1];
    broker->response_fd = response_fds[0];
    broker->child = child;
    return true;
}

size_t file_broker_read(FileBroker *broker, const char *path, void *buffer, size_t capacity)
{
    if (broker == NULL || broker->request_fd < 0 || path == NULL || buffer == NULL) {
        return 0;
    }
    size_t length = strlen(path);
    if (!valid_path(path, length)) {
        return 0;
    }
    uint8_t raw_length[2] = {(uint8_t)(length & 0xffu), (uint8_t)((length >> 8) & 0xffu)};
    if (!write_exact(broker->request_fd, raw_length, 2) ||
        !write_exact(broker->request_fd, (const uint8_t *)path, length)) {
        return 0;
    }
    uint8_t size_header[4];
    if (!read_exact(broker->response_fd, size_header, 4)) {
        return 0;
    }
    size_t total = (size_t)size_header[0] | ((size_t)size_header[1] << 8) |
                   ((size_t)size_header[2] << 16) | ((size_t)size_header[3] << 24);
    if (total == 0 || total > capacity) {
        return 0;
    }
    if (!read_exact(broker->response_fd, (uint8_t *)buffer, total)) {
        return 0;
    }
    return total;
}

void file_broker_stop(FileBroker *broker)
{
    if (broker == NULL) {
        return;
    }
    if (broker->request_fd >= 0) {
        (void)close(broker->request_fd);
        broker->request_fd = -1;
    }
    if (broker->response_fd >= 0) {
        (void)close(broker->response_fd);
        broker->response_fd = -1;
    }
    if (broker->child > 0) {
        int status;
        (void)waitpid(broker->child, &status, WNOHANG);
        broker->child = -1;
    }
}
