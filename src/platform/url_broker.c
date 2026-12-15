#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <fcntl.h>
#include "platform/url_broker.h"
#include "platform/broker_fds.h"

#include <errno.h>
#include <signal.h>
#include <time.h>
#include <stdint.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static bool valid_uri(const char *uri, size_t length)
{
    bool scheme_valid = (length > 7u && memcmp(uri, "http://", 7u) == 0) ||
                        (length > 8u && memcmp(uri, "https://", 8u) == 0);
    if (!scheme_valid || length == 0 || length > URL_BROKER_MAX_URI) {
        return false;
    }
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)uri[i];
        if (c <= 0x20u || c == 0x7fu) {
            return false;
        }
    }
    return true;
}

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

static void broker_loop(int fd)
{
    struct sigaction action = {0};
    /* SIG_IGN + SA_NOCLDWAIT: xdg-open grandchildren are fire-and-forget.
       a caught/default disposition without a reaper would leave one
       zombie per opened URL under this broker for its lifetime */
    action.sa_handler = SIG_IGN;
    action.sa_flags = SA_NOCLDWAIT;
    (void)sigaction(SIGCHLD, &action, NULL);

    for (;;) {
        uint8_t length = 0;
        if (!read_exact(fd, &length, 1)) {
            return;
        }
        char uri[URL_BROKER_MAX_URI + 1u];
        if (!read_exact(fd, (uint8_t *)uri, length)) {
            return;
        }
        uri[length] = '\0';
        if (!valid_uri(uri, length)) {
            continue;
        }
        /* rate-limit spawns: SA_NOCLDWAIT makes children untracked, so a
           hostile or broken stream of open requests would otherwise be
           an unbounded fork loop. 4/second is far beyond any legitimate
           click rate */
        struct timespec now = {0};
        (void)clock_gettime(CLOCK_MONOTONIC, &now);
        static time_t window_start = 0;
        static unsigned spawned = 0;
        if (now.tv_sec != window_start) {
            window_start = now.tv_sec;
            spawned = 0;
        }
        if (spawned >= 4u) {
            continue;
        }
        spawned++;
        pid_t child = fork();
        if (child == 0) {
            (void)signal(SIGCHLD, SIG_DFL); /* ignored dispositions survive exec */
            (void)close(fd);
            execlp("xdg-open", "xdg-open", uri, (char *)NULL);
            _exit(127);
        }
    }
}

void url_broker_init(UrlBroker *broker)
{
    broker->request_fd = -1;
    broker->child = -1;
}

bool url_broker_start(UrlBroker *broker)
{
    int fds[2];
    #ifdef __linux__
    if (pipe2(fds, O_CLOEXEC) != 0) {
#else
    if (pipe(fds) != 0) {
#endif
        return false;
    }
    (void)signal(SIGPIPE, SIG_IGN);
    pid_t child = fork();
    if (child < 0) {
        (void)close(fds[0]);
        (void)close(fds[1]);
        return false;
    }
    if (child == 0) {
        (void)close(fds[1]);
        broker_loop(broker_child_channel(fds[0]));
        _exit(0);
    }
    (void)close(fds[0]);
    broker->request_fd = fds[1];
    broker->child = child;
    return true;
}

bool url_broker_open(UrlBroker *broker, const char *uri)
{
    if (broker == NULL || broker->request_fd < 0 || uri == NULL) {
        return false;
    }
    size_t length = strlen(uri);
    if (!valid_uri(uri, length)) {
        return false;
    }
    uint8_t encoded_length = (uint8_t)length;
    return write_exact(broker->request_fd, &encoded_length, 1) &&
           write_exact(broker->request_fd, (const uint8_t *)uri, length);
}

void url_broker_stop(UrlBroker *broker)
{
    if (broker == NULL) {
        return;
    }
    if (broker->request_fd >= 0) {
        (void)close(broker->request_fd);
        broker->request_fd = -1;
    }
    if (broker->child > 0) {
        /* the old single WNOHANG probe raced the broker's EOF exit: it
           almost always returned 0, the pid was forgotten, and the
           broker then exited into a zombie that nothing ever reaped.
           poll briefly (EOF is the broker's exit path), escalate to
           SIGTERM/SIGKILL, and never forget the pid before it is ours
           no longer — ECHILD means already reaped/auto-reaped */
        pid_t child = broker->child;
        int status = 0;
        bool reaped = false;
        for (int attempt = 0; attempt < 20 && !reaped; attempt++) {
            pid_t result = waitpid(child, &status, WNOHANG);
            if (result == child || (result < 0 && errno == ECHILD)) reaped = true;
            else if (result < 0 && errno != EINTR) reaped = true;
            else {
                struct timespec delay = {.tv_sec = 0, .tv_nsec = 10000000L};
                (void)nanosleep(&delay, NULL);
            }
        }
        if (!reaped) (void)kill(child, SIGTERM);
        for (int attempt = 0; attempt < 20 && !reaped; attempt++) {
            pid_t result = waitpid(child, &status, WNOHANG);
            if (result == child || (result < 0 && errno == ECHILD)) reaped = true;
            else if (result < 0 && errno != EINTR) reaped = true;
            else {
                struct timespec delay = {.tv_sec = 0, .tv_nsec = 10000000L};
                (void)nanosleep(&delay, NULL);
            }
        }
        if (!reaped) {
            (void)kill(child, SIGKILL);
            for (;;) {
                pid_t result = waitpid(child, &status, 0);
                if (result == child || (result < 0 && errno != EINTR)) break;
            }
        }
        broker->child = -1;
    }
}
