#include "core/term.h"
#include "render/render.h"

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

int main(void)
{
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
