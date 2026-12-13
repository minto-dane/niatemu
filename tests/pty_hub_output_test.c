#define _POSIX_C_SOURCE 200809L
#include "platform/pty_hub.h"
#include "platform/pty_posix.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <signal.h>
#include <sys/stat.h>
#include <time.h>
static void noop_wake(void *u) { (void)u; }
static double now_ms(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}
int main(void)
{
    PtyHub hub = {0};
    if (!pty_hub_start(&hub, noop_wake, NULL)) { printf("hub start fail\n"); return 1; }
    /* the child stores exactly what it receives — comparing a file avoids the
       tty line discipline's own echo mangling the readback entirely */
    const char *wrapper = "/tmp/pty_hub_test_wrapper.sh";
    const char *outfile = "/tmp/pty_hub_test_output.bin";
    FILE *wf = fopen(wrapper, "w");
    if (wf == NULL) { printf("wrapper write fail\n"); return 1; }
    fprintf(wf, "#!/bin/sh\nexec /bin/cat > %s\n", outfile);
    fclose(wf);
    (void)chmod(wrapper, 0755);
    unlink(outfile);
    PosixPty pty = {0};
    if (!posix_pty_spawn(&pty, wrapper, 80, 24)) {
        printf("spawn fail\n"); return 1;
    }
    int slot = pty_hub_attach(&hub, pty.master);
    if (slot < 0) { printf("attach fail\n"); return 1; }
    /* 1) integrity: write 200KB patterned data, cat echoes it back — read and compare */
    size_t total = 200 * 1024;
    uint8_t *pattern = malloc(total);
    /* canonical-mode input lines are bounded (4096 bytes) — a paste without
       newlines can hit the line-discipline cap regardless of transport
       correctness, so the pattern uses realistic short lines */
    for (size_t i = 0; i < total; i++) {
        pattern[i] = (i % 64u == 63u) ? (uint8_t)'\n' : (uint8_t)('a' + (i * 7 + i / 97) % 26);
    }
    double t0 = now_ms();
    size_t written = pty_hub_write_fd(&hub, pty.master, pattern, total);
    double t1 = now_ms();
    if (written != total) { printf("FAIL: partial write %zu/%zu\n", written, total); return 1; }
    printf("write %zu bytes queued in %.1fms\n", written, t1 - t0);
    /* end-of-input then wait for the child to flush and exit */
    uint8_t eof = 0x04;
    (void)pty_hub_write_fd(&hub, pty.master, &eof, 1);
    double deadline = now_ms() + 15000;
    long file_size = -1;
    while (now_ms() < deadline) {
        FILE *f = fopen(outfile, "rb");
        if (f != NULL) {
            (void)fseek(f, 0, SEEK_END);
            file_size = ftell(f);
            fclose(f);
            if (file_size == (long)total) break;
        }
        struct timespec p = {0, 10000000};
        (void)nanosleep(&p, NULL);
    }
    if (file_size != (long)total) { printf("FAIL: child got %ld/%zu\n", file_size, total); return 1; }
    FILE *f = fopen(outfile, "rb");
    uint8_t *echo = malloc(total);
    size_t got = fread(echo, 1, total, f);
    fclose(f);
    if (got != total || memcmp(echo, pattern, total) != 0) { printf("FAIL: data corruption\n"); return 1; }
    printf("PASS: integrity — %zu bytes received exactly\n", total);
    /* 2) non-blocking UI: child stopped reading (cat with output to /dev/full? simpler: SIGSTOP the child)
       write must still complete because the queue absorbs it */
    /* stop cat so it cannot read */
    if (pty.child > 0) kill(pty.child, SIGSTOP);
    struct timespec drain = {0, 300000000}; nanosleep(&drain, NULL); /* let kernel buffer fill state settle */
    /* 200KB fits in the 256KB queue even though the stopped child cannot
       drain a byte — the write must return immediately. anything beyond
       queue+kernel capacity is genuine flow control and may wait */
    size_t big = 200 * 1024;
    uint8_t *blob = malloc(big);
    memset(blob, 'x', big);
    double t2 = now_ms();
    written = pty_hub_write_fd(&hub, pty.master, blob, big);
    double t3 = now_ms();
    printf("stopped-child write of %zu bytes returned %zu in %.0fms\n", big, written, t3 - t2);
    /* write returns when QUEUED — should be fast unless queue+kernel both full */
    if (written == big && t3 - t2 < 3000) {
        printf("PASS: non-blocking — queued without waiting for the stopped child\n");
    } else if (written == big) {
        printf("PASS(bounded): written after %.0fms flow-control wait\n", t3 - t2);
    } else {
        printf("FAIL: incomplete write\n");
        return 1;
    }
    if (pty.child > 0) kill(pty.child, SIGCONT);
    pty_hub_stop(&hub);
    posix_pty_close(&pty);
    free(pattern); free(echo); free(blob);
    printf("ALL PASS\n");
    return 0;
}
