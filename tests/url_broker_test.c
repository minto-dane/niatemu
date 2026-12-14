#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "platform/url_broker.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        return 1; \
    } \
} while (0)

static bool read_file(const char *path, char *buffer, size_t capacity)
{
    FILE *file = fopen(path, "re");
    if (file == NULL) return false;
    size_t length = fread(buffer, 1, capacity - 1u, file);
    bool ok = ferror(file) == 0;
    fclose(file);
    buffer[length] = '\0';
    return ok;
}

int main(void)
{
    char directory[] = "/tmp/niatemu-broker-test-XXXXXX";
    CHECK(mkdtemp(directory) != NULL);
    char script_path[512];
    char output_path[512];
    CHECK(snprintf(script_path, sizeof(script_path), "%s/xdg-open", directory) > 0);
    CHECK(snprintf(output_path, sizeof(output_path), "%s/opened", directory) > 0);

    FILE *script = fopen(script_path, "we");
    CHECK(script != NULL);
    fprintf(script, "#!/bin/sh\nprintf '%%s\\n' \"$1\" >> '%s'\n", output_path);
    CHECK(fclose(script) == 0);
    CHECK(chmod(script_path, 0700) == 0);
    CHECK(setenv("PATH", directory, 1) == 0);

    UrlBroker broker;
    url_broker_init(&broker);
    CHECK(url_broker_start(&broker));
    CHECK(url_broker_open(&broker, "https://example.invalid/safe"));
    CHECK(!url_broker_open(&broker, "file:///etc/passwd"));
    CHECK(!url_broker_open(&broker, "https://example.invalid/not safe"));

    char output[512] = {0};
    bool observed = false;
    for (unsigned i = 0; i < 100; i++) {
        if (read_file(output_path, output, sizeof(output))) {
            observed = true;
            break;
        }
        struct timespec delay = {.tv_sec = 0, .tv_nsec = 20000000L};
        nanosleep(&delay, NULL);
    }
    /* stop must actually reap the broker child: a zombie still answers
       kill(pid, 0), a reaped pid is gone (ESRCH). the old single-WNOHANG
       stop raced the broker's exit and stranded exactly that zombie */
    pid_t broker_pid = broker.child;
    url_broker_stop(&broker);
    CHECK(broker_pid > 0);
    CHECK(kill(broker_pid, 0) < 0 && errno == ESRCH);
    CHECK(observed);
    CHECK(strcmp(output, "https://example.invalid/safe\n") == 0);

    /* repeated start/stop cycles must not accumulate defunct children */
    for (unsigned cycle = 0; cycle < 3; cycle++) {
        UrlBroker again;
        url_broker_init(&again);
        CHECK(url_broker_start(&again));
        pid_t again_pid = again.child;
        url_broker_stop(&again);
        CHECK(again_pid > 0);
        CHECK(kill(again_pid, 0) < 0 && errno == ESRCH);
        CHECK(again.child == -1);
    }

    unlink(script_path);
    unlink(output_path);
    rmdir(directory);
    puts("url broker behavior tests passed");
    return 0;
}
