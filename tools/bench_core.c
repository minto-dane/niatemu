#define _POSIX_C_SOURCE 200809L

#include "core/term.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

static double clock_seconds(clockid_t clock)
{
    struct timespec now;
    if (clock_gettime(clock, &now) != 0) {
        return 0.0;
    }
    return (double)now.tv_sec + (double)now.tv_nsec / 1000000000.0;
}

int main(int argc, char **argv)
{
    unsigned iterations = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 10) : 20000;
    if (iterations == 0) {
        return 2;
    }

    TermConfig config = {
        .columns = 80,
        .rows = 24,
        .max_columns = 160,
        .max_rows = 80,
        .scrollback_lines = 1000,
    };
    TermError error = TERM_ERROR_NONE;
    TermTerminal *terminal = term_new(&config, &error);
    if (terminal == NULL) {
        return 2;
    }

    const char ascii_chunk[] = "abcdefghij klmnop qrstuv wxyz 0123456789 terminal output benchmark line\r\n";
    const char grapheme_chunk[] = "e\xcc\x81 terminal \xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x92\xbb grapheme benchmark line\r\n";
    bool grapheme_workload = argc > 2 && strcmp(argv[2], "grapheme") == 0;
    bool varying_workload = argc > 2 && strcmp(argv[2], "varying") == 0;
    char varying_chunk[] = "0000000000 klmnop qrstuv wxyz 0123456789 terminal output benchmark line\r\n";
    const char *chunk = varying_workload ? varying_chunk : grapheme_workload ? grapheme_chunk : ascii_chunk;
    size_t chunk_length = strlen(chunk);
    double start = clock_seconds(CLOCK_MONOTONIC);
    double cpu_start = clock_seconds(CLOCK_PROCESS_CPUTIME_ID);
    size_t bytes = 0;
    for (unsigned i = 0; i < iterations; i++) {
        if (varying_workload) {
            for (size_t digit = 10; digit > 0; digit--) {
                if (++varying_chunk[digit - 1] <= '9') break;
                varying_chunk[digit - 1] = '0';
            }
        }
        bytes += term_write(terminal, (const uint8_t *)chunk, chunk_length);
    }
    double elapsed = clock_seconds(CLOCK_MONOTONIC) - start;
    double cpu_elapsed = clock_seconds(CLOCK_PROCESS_CPUTIME_ID) - cpu_start;
    if (!term_validate_invariants(terminal)) {
        fprintf(stderr, "invariant failure\n");
        term_free(terminal);
        return 1;
    }

    struct rusage usage;
    long max_rss_kib = 0;
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        max_rss_kib = usage.ru_maxrss;
    }

    printf("bytes=%zu elapsed=%.6f throughput=%.1fMiB/s cpu=%.6f cpu_throughput=%.1fMiB/s maxrss=%ldKiB\n",
           bytes,
           elapsed,
           elapsed > 0.0 ? (double)bytes / elapsed / (1024.0 * 1024.0) : 0.0,
           cpu_elapsed,
           cpu_elapsed > 0.0 ? (double)bytes / cpu_elapsed / (1024.0 * 1024.0) : 0.0,
           max_rss_kib);
    term_free(terminal);
    return 0;
}
