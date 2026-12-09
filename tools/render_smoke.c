#include "core/term.h"
#include "render/render.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "render smoke failure %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        return 1; \
    } \
} while (0)

static size_t differing_pixels(const uint32_t *before, const uint32_t *after, size_t count)
{
    size_t differences = 0;
    for (size_t i = 0; i < count; i++) {
        if (before[i] != after[i]) differences++;
    }
    return differences;
}

static bool pixels_equal(const uint32_t *before, const uint32_t *after, size_t count)
{
    return differing_pixels(before, after, count) == 0;
}

static unsigned long pixel_brightness_sum(const uint32_t *pixels, size_t count)
{
    unsigned long sum = 0;
    for (size_t i = 0; i < count; i++) {
        sum += (pixels[i] & 0xffu) + ((pixels[i] >> 8u) & 0xffu) + ((pixels[i] >> 16u) & 0xffu);
    }
    return sum;
}

int main(void)
{
    TermConfig config = {
        .columns = 20,
        .rows = 4,
        .max_columns = 40,
        .max_rows = 10,
        .scrollback_lines = 10,
    };
    TermError error = TERM_ERROR_NONE;
    TermTerminal *terminal = term_new(&config, &error);
    CHECK(terminal != NULL && error == TERM_ERROR_NONE);
    TermRenderer *renderer = term_renderer_new(20, 4);
    CHECK(renderer != NULL);

    const char input[] = "e\xcc\x81";
    CHECK(term_write(terminal, (const uint8_t *)input, strlen(input)) == strlen(input));
    CHECK(term_renderer_draw(renderer, terminal));

    size_t pixel_count = (size_t)term_renderer_pixel_width(renderer) * (size_t)term_renderer_pixel_height(renderer);
    uint32_t *before = malloc(pixel_count * sizeof(uint32_t));
    CHECK(before != NULL);
    memcpy(before, term_renderer_pixels(renderer), pixel_count * sizeof(uint32_t));
    uint8_t red_cursor[3] = {0xff, 0x00, 0x00};
    term_renderer_set_color_state(renderer, NULL, NULL, red_cursor, NULL);
    CHECK(term_renderer_draw(renderer, terminal));
    CHECK(!pixels_equal(before, term_renderer_pixels(renderer), pixel_count));
    uint8_t default_cursor[3] = {0xdd, 0xdd, 0xdd};
    term_renderer_set_color_state(renderer, NULL, NULL, default_cursor, NULL);
    CHECK(term_renderer_draw(renderer, terminal));
    CHECK(pixels_equal(before, term_renderer_pixels(renderer), pixel_count));

    size_t width_before = differing_pixels(before, term_renderer_pixels(renderer), pixel_count);
    CHECK(width_before == 0);
    CHECK(term_renderer_draw(renderer, terminal));
    CHECK(pixels_equal(before, term_renderer_pixels(renderer), pixel_count));
    memcpy(before, term_renderer_pixels(renderer), pixel_count * sizeof(uint32_t));
    term_renderer_invalidate(renderer);
    CHECK(term_renderer_draw(renderer, terminal));
    CHECK(pixels_equal(before, term_renderer_pixels(renderer), pixel_count));

    CHECK(term_write(terminal, (const uint8_t *)"x", 1) == 1);
    CHECK(term_renderer_draw(renderer, terminal));
    memcpy(before, term_renderer_pixels(renderer), pixel_count * sizeof(uint32_t));
    term_renderer_invalidate(renderer);
    CHECK(term_renderer_draw(renderer, terminal));
    CHECK(pixels_equal(before, term_renderer_pixels(renderer), pixel_count));

    CHECK(term_renderer_draw(renderer, terminal));
    memcpy(before, term_renderer_pixels(renderer), pixel_count * sizeof(uint32_t));
    const char normal_n[] = "\x1b[22m\x1b[HN";
    CHECK(term_write(terminal, (const uint8_t *)normal_n, strlen(normal_n)) == strlen(normal_n));
    CHECK(term_renderer_draw(renderer, terminal));
    unsigned long normal_brightness = pixel_brightness_sum(term_renderer_pixels(renderer), pixel_count);
    const char faint_n[] = "\x1b[2m\x1b[HN";
    CHECK(term_write(terminal, (const uint8_t *)faint_n, strlen(faint_n)) == strlen(faint_n));
    CHECK(term_renderer_draw(renderer, terminal));
    unsigned long faint_brightness = pixel_brightness_sum(term_renderer_pixels(renderer), pixel_count);
    CHECK(faint_brightness < normal_brightness);

    const char steady_cursor[] = "\x1b[2 q";
    CHECK(term_write(terminal, (const uint8_t *)steady_cursor, strlen(steady_cursor)) == strlen(steady_cursor));
    CHECK(term_renderer_draw(renderer, terminal));
    memcpy(before, term_renderer_pixels(renderer), pixel_count * sizeof(uint32_t));
    term_renderer_set_blink_visible(renderer, false);
    CHECK(term_renderer_draw(renderer, terminal));
    CHECK(pixels_equal(before, term_renderer_pixels(renderer), pixel_count));
    const char blinking_cursor[] = "\x1b[1 q";
    CHECK(term_write(terminal, (const uint8_t *)blinking_cursor, strlen(blinking_cursor)) == strlen(blinking_cursor));
    CHECK(term_renderer_draw(renderer, terminal));
    CHECK(!pixels_equal(before, term_renderer_pixels(renderer), pixel_count));
    term_renderer_set_blink_visible(renderer, true);
    CHECK(term_renderer_draw(renderer, terminal));

    const char reverse_input[] = "\x1b[?5h";
    CHECK(term_write(terminal, (const uint8_t *)reverse_input, strlen(reverse_input)) == strlen(reverse_input));
    CHECK(term_renderer_draw(renderer, terminal));
    CHECK(!pixels_equal(before, term_renderer_pixels(renderer), pixel_count));
    const char normal_input[] = "\x1b[?5l";
    CHECK(term_write(terminal, (const uint8_t *)normal_input, strlen(normal_input)) == strlen(normal_input));
    CHECK(term_renderer_draw(renderer, terminal));

    const char red_input[] = "\x1b[31mr";
    CHECK(term_write(terminal, (const uint8_t *)red_input, strlen(red_input)) == strlen(red_input));
    CHECK(term_renderer_draw(renderer, terminal));
    memcpy(before, term_renderer_pixels(renderer), pixel_count * sizeof(uint32_t));
    uint8_t palette[256][3] = {0};
    palette[1][0] = 0x01;
    palette[1][1] = 0x02;
    palette[1][2] = 0x03;
    term_renderer_set_color_state(renderer, NULL, NULL, NULL, (const uint8_t (*)[3])palette);
    CHECK(term_renderer_draw(renderer, terminal));
    CHECK(!pixels_equal(before, term_renderer_pixels(renderer), pixel_count));

    term_renderer_draw_preedit(renderer, 0, 0, "\xe3\x81\x82\xe3\x81\x84");
    size_t preedit_differences = differing_pixels(before, term_renderer_pixels(renderer), pixel_count);
    CHECK(preedit_differences > 20);

    free(before);
    term_renderer_free(renderer);
    term_free(terminal);
    return 0;
}
