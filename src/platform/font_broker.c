#if defined(__linux__)
#define _GNU_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif

#include "platform/font_broker.h"
#include "platform/broker_fds.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <linux/memfd.h>
#include <linux/openat2.h>
#include <sys/syscall.h>
#endif

#define FONT_BROKER_MAGIC 0x41474642u
#define FONT_BROKER_RESPONSE_MAGIC 0x41474652u
#define FONT_BROKER_MAX_PATH 512u
#define FONT_BROKER_MAX_SIZE (64u * 1024u * 1024u)

typedef struct FontBrokerRequest {
    uint32_t magic;
    char path[FONT_BROKER_MAX_PATH];
} FontBrokerRequest;

typedef struct FontBrokerResponse {
    uint32_t magic;
    int32_t status;
    uint64_t size;
} FontBrokerResponse;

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

static bool send_fd(int socket, int fd, const void *bytes, size_t length)
{
    char control[CMSG_SPACE(sizeof(int))];
    uint8_t copy[sizeof(FontBrokerResponse)];
    memcpy(copy, bytes, length);
    struct iovec iov = {.iov_base = copy, .iov_len = length};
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

static bool send_response(int socket, const FontBrokerResponse *response, int fd)
{
    if (fd >= 0) return send_fd(socket, fd, response, sizeof(*response));
    return write_all(socket, response, sizeof(*response));
}

static bool receive_response(int socket, FontBrokerResponse *response, int *fd)
{
    char control[CMSG_SPACE(sizeof(int))];
    struct iovec iov = {.iov_base = response, .iov_len = sizeof(*response)};
    struct msghdr message;
    memset(&message, 0, sizeof(message));
    message.msg_iov = &iov;
    message.msg_iovlen = 1;
    message.msg_control = control;
    message.msg_controllen = sizeof(control);
    ssize_t received;
    do {
        received = recvmsg(socket, &message, 0);
    } while (received < 0 && errno == EINTR);
    if (received != (ssize_t)sizeof(*response)) return false;
    *fd = -1;
    struct cmsghdr *header = CMSG_FIRSTHDR(&message);
    if (header != NULL && header->cmsg_level == SOL_SOCKET && header->cmsg_type == SCM_RIGHTS &&
        header->cmsg_len >= CMSG_LEN(sizeof(int))) {
        memcpy(fd, CMSG_DATA(header), sizeof(int));
    }
    return true;
}

static bool has_font_extension(const char *path)
{
    static const char *const extensions[] = {
        ".ttf", ".otf", ".ttc", ".otc", ".woff", ".woff2", ".pcf", ".pcf.gz", ".bdf", ".bdf.gz",
    };
    size_t length = strlen(path);
    for (size_t index = 0; index < sizeof(extensions) / sizeof(extensions[0]); index++) {
        size_t extension_length = strlen(extensions[index]);
        if (length >= extension_length && memcmp(path + length - extension_length, extensions[index], extension_length) == 0) return true;
    }
    return false;
}

static bool approved_font_path(const char *path)
{
    if (path[0] != '/' || strstr(path, "/../") != NULL || !has_font_extension(path)) return false;
    static const char system_prefix[] = "/usr/share/fonts/";
    static const char local_system_prefix[] = "/usr/local/share/fonts/";
    if (memcmp(path, system_prefix, sizeof(system_prefix) - 1u) == 0 ||
        memcmp(path, local_system_prefix, sizeof(local_system_prefix) - 1u) == 0) return true;
    const char *home = getenv("HOME");
    if (home == NULL || home[0] != '/') return false;
    char prefix[512];
    int length = snprintf(prefix, sizeof(prefix), "%s/.local/share/fonts/", home);
    if (length > 0 && (size_t)length < sizeof(prefix) && memcmp(path, prefix, (size_t)length) == 0) return true;
    length = snprintf(prefix, sizeof(prefix), "%s/.fonts/", home);
    return length > 0 && (size_t)length < sizeof(prefix) && memcmp(path, prefix, (size_t)length) == 0;
}

#if defined(__linux__)
static int open_no_symlinks(const char *path)
{
    /* openat2 with RESOLVE_NO_SYMLINKS covers intermediate components too —
       O_NOFOLLOW alone only guards the final element, so a symlinked font
       directory could redirect the read outside the approved tree */
    struct open_how how = {
        .flags = O_RDONLY | O_CLOEXEC,
        .resolve = RESOLVE_NO_SYMLINKS,
    };
    return (int)syscall(SYS_openat2, AT_FDCWD, path, &how, sizeof(how));
}
#endif

/* copy the font into a sealed memfd and hand THAT to the client. mapping a
   shared file leaves the client exposed to SIGBUS if the file is truncated
   after the size check; a memfd has no external writers, so truncation of
   the original font file can never fault the mapping. seals close the memfd
   itself against shrinking too */
static int copy_to_memfd(int source, uint64_t size)
{
#if defined(__linux__)
    int memfd = (int)syscall(SYS_memfd_create, "niatemu-font", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (memfd < 0) return -1;
    char buffer[65536];
    uint64_t remaining = size;
    while (remaining != 0) {
        size_t want = remaining < sizeof(buffer) ? (size_t)remaining : sizeof(buffer);
        ssize_t got = read(source, buffer, want);
        if (got <= 0) {
            if (got < 0 && errno == EINTR) continue;
            close(memfd);
            return -1;
        }
        const char *position = buffer;
        ssize_t left = got;
        while (left != 0) {
            ssize_t written = write(memfd, position, (size_t)left);
            if (written < 0) {
                if (errno == EINTR) continue;
                close(memfd);
                return -1;
            }
            position += written;
            left -= written;
        }
        remaining -= (uint64_t)got;
    }
    (void)fcntl(memfd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SEAL);
    if (lseek(memfd, 0, SEEK_SET) < 0) {
        close(memfd);
        return -1;
    }
    return memfd;
#else
    (void)source;
    (void)size;
    return -1;
#endif
}

static int open_approved_font(const char *path)
{
    if (!approved_font_path(path)) return -1;
#if defined(__linux__)
    int fd = open_no_symlinks(path);
#else
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
#endif
    if (fd < 0) return -1;
    struct stat status;
    if (fstat(fd, &status) != 0 || !S_ISREG(status.st_mode) || status.st_size <= 0 ||
        (uint64_t)status.st_size > FONT_BROKER_MAX_SIZE) {
        close(fd);
        return -1;
    }
    int memfd = copy_to_memfd(fd, (uint64_t)status.st_size);
    close(fd);
    return memfd;
}

static void font_broker_loop(int socket)
{
    for (;;) {
        FontBrokerRequest request;
        if (!read_all(socket, &request, sizeof(request))) break;
        request.path[sizeof(request.path) - 1u] = '\0';
        int fd = request.magic == FONT_BROKER_MAGIC ? open_approved_font(request.path) : -1;
        struct stat status;
        uint64_t size = 0;
        if (fd >= 0 && fstat(fd, &status) == 0) size = (uint64_t)status.st_size;
        FontBrokerResponse response = {
            .magic = FONT_BROKER_RESPONSE_MAGIC,
            .status = fd >= 0 ? 0 : -1,
            .size = size,
        };
        (void)send_response(socket, &response, fd);
        if (fd >= 0) close(fd);
    }
    _exit(0);
}

void font_broker_init(FontBroker *broker)
{
    broker->socket = -1;
    broker->child = -1;
}

bool font_broker_start(FontBroker *broker)
{
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0) return false;
    pid_t parent_pid = getpid();
    pid_t child = fork();
    if (child < 0) {
        close(pair[0]);
        close(pair[1]);
        return false;
    }
    if (child == 0) {
        close(pair[0]);
        /* this broker serves exactly one ui process and never migrates:
           die with it even if the socket stays alive through an inherited
           descriptor in a forked sibling */
        (void)prctl(PR_SET_PDEATHSIG, SIGTERM, 0, 0, 0);
        if (getppid() != parent_pid) _exit(0);
        font_broker_loop(broker_child_channel(pair[1]));
    }
    close(pair[1]);
    broker->socket = pair[0];
    broker->child = child;
    return true;
}

bool font_broker_load(FontBroker *broker, const char *path, FontBrokerMemory *memory)
{
    memory->mapping = NULL;
    memory->length = 0;
    if (broker->socket < 0 || path == NULL || strlen(path) >= FONT_BROKER_MAX_PATH) return false;
    FontBrokerRequest request = {.magic = FONT_BROKER_MAGIC};
    memcpy(request.path, path, strlen(path) + 1u);
    if (!write_all(broker->socket, &request, sizeof(request))) return false;
    FontBrokerResponse response;
    int fd = -1;
    if (!receive_response(broker->socket, &response, &fd) || response.magic != FONT_BROKER_RESPONSE_MAGIC ||
        response.status != 0 || response.size == 0 || response.size > FONT_BROKER_MAX_SIZE || fd < 0) {
        if (fd >= 0) close(fd);
        return false;
    }
    void *mapping = mmap(NULL, (size_t)response.size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (mapping == MAP_FAILED) return false;
    memory->mapping = mapping;
    memory->length = (size_t)response.size;
    return true;
}

void font_broker_memory_release(FontBrokerMemory *memory)
{
    if (memory->mapping != NULL) (void)munmap(memory->mapping, memory->length);
    memory->mapping = NULL;
    memory->length = 0;
}

/* reap one owned broker child with escalation: closing its socket gives
   it an EOF exit path, SIGTERM covers a wedged loop, SIGKILL is the last
   resort. EINTR retries; ECHILD (already reaped, or auto-reaped under an
   inherited SIG_IGN) ends the wait instead of spinning on a dead pid */
static void broker_reap_child(pid_t child)
{
    if (child <= 0) return;
    int status = 0;
    for (int attempt = 0; attempt < 20; attempt++) {
        pid_t result = waitpid(child, &status, WNOHANG);
        if (result == child || (result < 0 && errno == ECHILD)) return;
        if (result < 0 && errno != EINTR) return;
        struct timespec delay = {.tv_sec = 0, .tv_nsec = 10000000L};
        (void)nanosleep(&delay, NULL);
    }
    (void)kill(child, SIGTERM);
    for (int attempt = 0; attempt < 20; attempt++) {
        pid_t result = waitpid(child, &status, WNOHANG);
        if (result == child || (result < 0 && errno == ECHILD)) return;
        if (result < 0 && errno != EINTR) return;
        struct timespec delay = {.tv_sec = 0, .tv_nsec = 10000000L};
        (void)nanosleep(&delay, NULL);
    }
    (void)kill(child, SIGKILL);
    for (;;) {
        pid_t result = waitpid(child, &status, 0);
        if (result == child || (result < 0 && errno != EINTR)) return;
    }
}

void font_broker_stop(FontBroker *broker)
{
    if (broker->socket >= 0) {
        close(broker->socket);
        broker->socket = -1;
    }
    if (broker->child > 0) {
        broker_reap_child(broker->child);
        broker->child = -1;
    }
}
