#include "core/term.h"
#include "render/render.h"

#include <fcft/fcft.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "ligature test failure %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        return 1; \
    } \
} while (0)

static size_t differing_pixels(const uint32_t *left, const uint32_t *right, size_t count)
{
    size_t differences = 0;
    for (size_t index = 0; index < count; index++) {
        if (left[index] != right[index]) differences++;
    }
    return differences;
}

static uint32_t *render_text(const char *text, bool ligatures, size_t *pixel_count)
{
    TermConfig terminal_config = {
        .columns = 12,
        .rows = 2,
        .max_columns = 12,
        .max_rows = 2,
        .scrollback_lines = 0,
    };
    TermError error = TERM_ERROR_NONE;
    TermTerminal *terminal = term_new(&terminal_config, &error);
    if (terminal == NULL) return NULL;
    TermRendererConfig renderer_config = {
        .font_size = 12,
        .font_family = "JetBrains Mono",
        .ligatures = ligatures,
        .foreground = {0xdd, 0xdd, 0xdd},
        .background = {0x00, 0x00, 0x00},
    };
    TermRenderer *renderer = term_renderer_new_configured(12, 2, &renderer_config);
    if (renderer == NULL) {
        term_free(terminal);
        return NULL;
    }
    if (term_write(terminal, (const uint8_t *)text, strlen(text)) != strlen(text) ||
        !term_renderer_draw(renderer, terminal)) {
        term_renderer_free(renderer);
        term_free(terminal);
        return NULL;
    }
    *pixel_count = (size_t)term_renderer_pixel_width(renderer) * (size_t)term_renderer_pixel_height(renderer);
    uint32_t *copy = malloc(*pixel_count * sizeof(uint32_t));
    if (copy != NULL) memcpy(copy, term_renderer_pixels(renderer), *pixel_count * sizeof(uint32_t));
    term_renderer_free(renderer);
    term_free(terminal);
    return copy;
}

/* Compare the live contiguous-row atlas against independent, uncached
   full paints through the generic cell provider. Include a padded target,
   cursor moves, changing colors, scrolling and blink phase changes. */
static int compare_scrolled_frames(void)
{
    TermConfig config = {.columns = 47, .rows = 7, .max_columns = 47, .max_rows = 7,
                         .scrollback_lines = 8};
    TermTerminal *term = term_new(&config, NULL);
    TermRenderer *fast = term_renderer_new(47, 7);
    TermRenderer *reference = term_renderer_new(47, 7);
    CHECK(term != NULL && fast != NULL && reference != NULL);
    size_t width = (size_t)term_renderer_pixel_width(fast);
    size_t height = (size_t)term_renderer_pixel_height(fast);
    size_t stride = width + 8;
    uint32_t *pixels = calloc(stride * height, sizeof(*pixels));
    CHECK(pixels != NULL && term_renderer_set_external_pixels(fast, pixels, stride * sizeof(*pixels)));
    const char *const lines[] = {"abc => xyz 123456789\r\n", "\x1b[31mRED\x1b[0m green\r\n",
                                 "\x1b[5mblink\x1b[0m\r\n", "日本語 a\xcc\x81\r\n",
                                 "gypq abc => xyz\r\n", "\x1b[7minverse\x1b[0m\r\n"};
    for (unsigned i = 0; i < 48; i++) {
        const char *text = lines[i % (sizeof(lines) / sizeof(lines[0]))];
        CHECK(term_write(term, (const uint8_t *)text, strlen(text)) == strlen(text));
        if (i == 19) {
            const uint8_t fg[3] = {225, 164, 90};
            term_renderer_set_color_state(fast, fg, NULL, NULL, NULL);
            term_renderer_set_color_state(reference, fg, NULL, NULL, NULL);
        }
        term_renderer_set_blink_visible(fast, (i & 2u) != 0);
        term_renderer_set_blink_visible(reference, (i & 2u) != 0);
        TermCellView view = term_view_from_terminal(term);
        view.row_cells = NULL;
        term_renderer_invalidate(reference);
        CHECK(term_renderer_draw_view(reference, &view, 0, 0, 0));
        CHECK(term_renderer_draw(fast, term));
        for (size_t y = 0; y < height; y++) {
            CHECK(memcmp(pixels + y * stride, term_renderer_pixels(reference) + y * width,
                         width * sizeof(*pixels)) == 0);
            CHECK(pixels[y * stride + width] == 0);
        }
    }
    term_renderer_free(fast);
    term_renderer_free(reference);
    term_free(term);
    free(pixels);
    return 0;
}

/* Compare the grid shortcut to the full shaper, including mixed-script
   boundaries. The run must remain usable across glyph cache eviction. */
static int compare_grid_glyphs(void)
{
    const char *names[] = {"JetBrains Mono:size=12"};
    struct fcft_font *font = fcft_from_name(1, names, NULL);
    CHECK(font != NULL);
    const char *samples[] = {"0123456789", "time14:51:15", "log-3.14159", "a=>b", "===", "abcdef"};
    for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); i++) {
        size_t n = strlen(samples[i]);
        uint32_t text[32];
        for (size_t j = 0; j < n; j++) text[j] = (uint8_t)samples[i][j];
        struct fcft_text_run *run = fcft_rasterize_text_run_utf32(font, n, text, FCFT_SUBPIXEL_DEFAULT);
        CHECK(run != NULL);
        uint32_t cluster[] = {'e', 0x301};
        (void)fcft_rasterize_grapheme_utf32(font, 2, cluster, FCFT_SUBPIXEL_DEFAULT);
        fcft_trim_grid_cache(font, 1, 1);
        if (fcft_simple_grid_run(font, n, text)) {
            CHECK(run->count == n);
            for (size_t j = 0; j < n; j++) {
                const struct fcft_glyph *g = fcft_rasterize_char_utf32(font, text[j], FCFT_SUBPIXEL_DEFAULT);
                const struct fcft_glyph *ref = run->glyphs[j];
                CHECK(g != NULL && run->cluster[j] == (int)j);
                CHECK(g->x == ref->x && g->y == ref->y && g->width == ref->width && g->height == ref->height);
                pixman_format_code_t format = pixman_image_get_format(g->pix);
                CHECK(format == pixman_image_get_format(ref->pix));
                size_t bytes = ((size_t)g->width * PIXMAN_FORMAT_BPP(format) + 7u) / 8u;
                /* Scanline padding is allocator data, not raster output. */
                for (size_t row = 0; row < (size_t)g->height; row++) {
                    const uint8_t *a = (const uint8_t *)pixman_image_get_data(g->pix);
                    const uint8_t *b = (const uint8_t *)pixman_image_get_data(ref->pix);
                    CHECK(memcmp(a + row * (size_t)pixman_image_get_stride(g->pix),
                                 b + row * (size_t)pixman_image_get_stride(ref->pix), bytes) == 0);
                }
            }
        }
        fcft_text_run_destroy(run);
    }
    fcft_destroy(font);
    return 0;
}

int main(void)
{
    CHECK(compare_scrolled_frames() == 0);
    CHECK(compare_grid_glyphs() == 0);
    size_t count = 0;
    uint32_t *plain_enabled = render_text("ab", true, &count);
    uint32_t *plain_disabled = render_text("ab", false, &count);
    uint32_t *ligature_enabled = render_text("a=>b", true, &count);
    uint32_t *ligature_disabled = render_text("a=>b", false, &count);
    CHECK(plain_enabled != NULL && plain_disabled != NULL && ligature_enabled != NULL && ligature_disabled != NULL);
    size_t plain_differences = differing_pixels(plain_enabled, plain_disabled, count);
    size_t ligature_differences = differing_pixels(ligature_enabled, ligature_disabled, count);
    CHECK(plain_differences == 0);
    CHECK(ligature_differences > 20);
    free(plain_enabled);
    free(plain_disabled);
    free(ligature_enabled);
    free(ligature_disabled);
    return 0;
}
