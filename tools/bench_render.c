#define _POSIX_C_SOURCE 199309L
#include "core/term.h"
#include "render/render.h"

#include <stdio.h>
#include <time.h>
#include <string.h>

static double elapsed_seconds(struct timespec start, struct timespec end)
{
    return (double)(end.tv_sec - start.tv_sec) + (double)(end.tv_nsec - start.tv_nsec) / 1000000000.0;
}

int main(void)
{
    TermConfig config = {
        .columns = 80,
        .rows = 24,
        .max_columns = 160,
        .max_rows = 80,
        .scrollback_lines = 1000,
    };
    TermTerminal *terminal = term_new(&config, NULL);
    TermRenderer *renderer = term_renderer_new(80, 24);
    if (terminal == NULL || renderer == NULL) {
        return 1;
    }
    const char *text = "render benchmark line with printable text\r\n";
    for (unsigned i = 0; i < 20; i++) {
        term_write(terminal, (const unsigned char *)text, strlen(text));
    }
    if (!term_renderer_draw(renderer, terminal)) {
        return 2;
    }

    enum { ITERATIONS = 1000 };
    struct timespec start;
    struct timespec end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (unsigned i = 0; i < ITERATIONS; i++) {
        if (!term_renderer_draw(renderer, terminal)) return 3;
    }
    clock_gettime(CLOCK_MONOTONIC, &end);
    double unchanged = elapsed_seconds(start, end);

    clock_gettime(CLOCK_MONOTONIC, &start);
    for (unsigned i = 0; i < ITERATIONS; i++) {
        term_write(terminal, (const unsigned char *)"x", 1);
        if (!term_renderer_draw(renderer, terminal)) return 4;
    }
    clock_gettime(CLOCK_MONOTONIC, &end);
    double changed = elapsed_seconds(start, end);

    clock_gettime(CLOCK_MONOTONIC, &start);
    for (unsigned i = 0; i < ITERATIONS; i++) {
        term_renderer_invalidate(renderer);
        if (!term_renderer_draw(renderer, terminal)) return 5;
    }
    clock_gettime(CLOCK_MONOTONIC, &end);
    double full = elapsed_seconds(start, end);

    printf("unchanged_frame_us=%.2f one_cell_frame_us=%.2f full_frame_us=%.2f iterations=%d\n",
           unchanged * 1000000.0 / (double)ITERATIONS,
           changed * 1000000.0 / (double)ITERATIONS,
           full * 1000000.0 / (double)ITERATIONS,
           ITERATIONS);
    term_renderer_free(renderer);
    term_free(terminal);
    return 0;
}
