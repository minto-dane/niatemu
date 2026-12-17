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


static unsigned pixel_luminance(const uint32_t *pixels, size_t pitch, int x, int y)
{
    uint32_t value = pixels[(size_t)y * pitch + (size_t)x];
    return ((value >> 16u) & 0xffu) + ((value >> 8u) & 0xffu) + (value & 0xffu);
}

static bool ink_within_columns(const uint32_t *pixels, size_t pitch, int width, int height,
                               int first, int end)
{
    if (end > width) end = width;
    for (int y = 0; y < height; y++) {
        for (int x = first; x < end; x++) {
            if (pixel_luminance(pixels, pitch, x, y) > 24u) return false;
        }
    }
    return true;
}

/* graphics characters must land on shared integer pixels: a horizontal
   line spans every cell boundary without a gap, and a vertical line is
   continuous down the row. */
static int check_box_drawing(void)
{
    TermConfig config = {.columns = 10, .rows = 3, .max_columns = 10, .max_rows = 3};
    TermTerminal *terminal = term_new(&config, NULL);
    TermRenderer *renderer = term_renderer_new(10, 3);
    CHECK(terminal != NULL && renderer != NULL);
    const char *text = "\x1b[?25l"
                       "\xe2\x94\x8c\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x90"   /* ┌────────┐ */
                       "\xe2\x94\x82        \xe2\x94\x82"                                                                                   /* │        │ */
                       "\xe2\x94\x94\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x98";  /* └────────┘ */
    CHECK(term_write(terminal, (const uint8_t *)text, strlen(text)) == strlen(text));
    CHECK(term_renderer_draw(renderer, terminal));
    const uint32_t *pixels = term_renderer_pixels(renderer);
    size_t pitch = term_renderer_pitch(renderer) / 4u;
    int width = term_renderer_pixel_width(renderer);
    int cell_width = term_renderer_cell_width(renderer);
    int cell_height = term_renderer_cell_height(renderer);
    int center_x = (cell_width - 1) / 2;
    int center_y = (cell_height - 1) / 2;
    for (int x = center_x; x <= 9 * cell_width + center_x && x < width; x++) {
        CHECK(pixel_luminance(pixels, pitch, x, center_y) > 24u);
        CHECK(pixel_luminance(pixels, pitch, x, 2 * cell_height + center_y) > 24u);
    }
    for (int y = center_y; y < 2 * cell_height; y++) {
        CHECK(pixel_luminance(pixels, pitch, center_x, y) > 24u);
        CHECK(pixel_luminance(pixels, pitch, 9 * cell_width + center_x, y) > 24u);
    }
    term_renderer_free(renderer);
    term_free(terminal);
    return 0;
}

/* every glyph must stay inside its cell: ink beyond the cell edge is
   erased by the neighbor's background fill and reads as a broken symbol */
static int check_symbols_stay_in_cell(void)
{
    static const char *const samples[] = {
        "\xe2\xa0\xbf",         /* ⠿ braille */
        "\xe2\x96\x88",         /* █ full block */
        "\xe2\x86\x92",         /* → arrow, oversized in most faces */
        "\xe2\x95\xb3",         /* ╳ box diagonal cross */
        "\xe2\x95\xad",         /* ╭ arc */
        "\xe2\x96\x91",         /* ░ light shade */
        "\xe2\x96\x9f",         /* ▟ quadrant */
    };
    TermConfig config = {.columns = 4, .rows = 2, .max_columns = 4, .max_rows = 2};
    TermTerminal *terminal = term_new(&config, NULL);
    TermRenderer *renderer = term_renderer_new(4, 2);
    CHECK(terminal != NULL && renderer != NULL);
    int cell_width = term_renderer_cell_width(renderer);
    int width = term_renderer_pixel_width(renderer);
    int height = term_renderer_pixel_height(renderer);
    size_t pitch = term_renderer_pitch(renderer) / 4u;
    for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); i++) {
        CHECK(term_write(terminal, (const uint8_t *)"\x1b[2J\x1b[H\x1b[?25l", 13) == 13);
        CHECK(term_write(terminal, (const uint8_t *)samples[i], strlen(samples[i])) == strlen(samples[i]));
        CHECK(term_renderer_draw(renderer, terminal));
        const uint32_t *pixels = term_renderer_pixels(renderer);
        CHECK(ink_within_columns(pixels, pitch, width, height, cell_width, width));
    }
    term_renderer_free(renderer);
    term_free(terminal);
    return 0;
}

/* block elements are exact fractions of the cell and stack seamlessly */
static int check_block_fractions(void)
{
    TermConfig config = {.columns = 4, .rows = 1, .max_columns = 4, .max_rows = 1};
    TermTerminal *terminal = term_new(&config, NULL);
    TermRenderer *renderer = term_renderer_new(4, 1);
    CHECK(terminal != NULL && renderer != NULL);
    const char *half = "\x1b[?25l\xe2\x96\x84";  /* ▄ */
    CHECK(term_write(terminal, (const uint8_t *)half, strlen(half)) == strlen(half));
    CHECK(term_renderer_draw(renderer, terminal));
    const uint32_t *pixels = term_renderer_pixels(renderer);
    size_t pitch = term_renderer_pitch(renderer) / 4u;
    int cell_height = term_renderer_cell_height(renderer);
    int cell_width = term_renderer_cell_width(renderer);
    int filled = (4 * cell_height + 4) / 8;
    for (int y = 0; y < cell_height; y++) {
        for (int x = 0; x < cell_width; x++) {
            bool lit = pixel_luminance(pixels, pitch, x, y) > 24u;
            CHECK(lit == (y >= cell_height - filled));
        }
    }
    term_renderer_free(renderer);
    term_free(terminal);
    return 0;
}

/* the presenter asks the renderer which rows were repainted to decide
   whether an overlay must be re-blended; unchanged rows must report false */
static int check_row_redraw_tracking(void)
{
    TermConfig config = {.columns = 4, .rows = 2, .max_columns = 4, .max_rows = 2};
    TermTerminal *terminal = term_new(&config, NULL);
    TermRenderer *renderer = term_renderer_new(4, 2);
    CHECK(terminal != NULL && renderer != NULL);
    CHECK(term_write(terminal, (const uint8_t *)"ab", 2) == 2);
    CHECK(term_renderer_draw(renderer, terminal));
    CHECK(term_renderer_row_redrawn(renderer, 0));
    CHECK(term_renderer_draw(renderer, terminal));
    CHECK(!term_renderer_row_redrawn(renderer, 0));
    CHECK(!term_renderer_row_redrawn(renderer, 1));
    CHECK(term_write(terminal, (const uint8_t *)"x", 1) == 1);
    CHECK(term_renderer_draw(renderer, terminal));
    CHECK(term_renderer_row_redrawn(renderer, 0));
    term_renderer_free(renderer);
    term_free(terminal);
    return 0;
}

int main(void)
{
    CHECK(check_box_drawing() == 0);
    CHECK(check_symbols_stay_in_cell() == 0);
    CHECK(check_block_fractions() == 0);
    CHECK(check_row_redraw_tracking() == 0);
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
