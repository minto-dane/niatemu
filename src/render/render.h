#ifndef NIATEMU_RENDER_H
#define NIATEMU_RENDER_H

#include "core/term.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct TermRenderer TermRenderer;

typedef struct TermRendererConfig {
    unsigned font_size;
    /* device-pixel scale for hidpi: fonts rasterize at font_size*scale so
     * one logical cell stays crisp instead of upscaled-blurry. 0 means 1. */
    float font_scale;
    char font_family[128];
    bool ligatures;
    unsigned minimum_contrast_x10;
    unsigned padding_x;
    unsigned padding_y;
    uint8_t foreground[3];
    uint8_t background[3];
    uint8_t palette[16][3];
} TermRendererConfig;

TermRenderer *term_renderer_new(uint16_t columns, uint16_t rows);
TermRenderer *term_renderer_new_configured(uint16_t columns, uint16_t rows, const TermRendererConfig *config);
void term_renderer_free(TermRenderer *renderer);
void term_renderer_invalidate(TermRenderer *renderer);
void term_renderer_set_blink_visible(TermRenderer *renderer, bool visible);
void term_renderer_set_color_state(TermRenderer *renderer, const uint8_t foreground[3],
                                   const uint8_t background[3], const uint8_t cursor[3],
                                   const uint8_t (*palette)[3]);
bool term_renderer_resize(TermRenderer *renderer, uint16_t columns, uint16_t rows);
bool term_renderer_draw(TermRenderer *renderer, const TermTerminal *terminal);
bool term_renderer_draw_scrolled(TermRenderer *renderer, const TermTerminal *terminal, uint16_t scroll_offset);
bool term_renderer_draw_scrolled_viewport(TermRenderer *renderer, const TermTerminal *terminal, uint16_t scroll_offset, int origin_x, int origin_y);

void term_renderer_draw_image(TermRenderer *renderer, const uint8_t *rgba, int width, int height,
                              int dest_x, int dest_y, int dest_width, int dest_height);
void term_renderer_blend_rect(TermRenderer *renderer, int x, int y, int width, int height,
                                 uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha);
void term_renderer_blend_chrome(TermRenderer *renderer, int x, int y, int width, int height,
                                uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha);
void term_renderer_draw_preedit(TermRenderer *renderer, int x, int y, const char *text);
void term_renderer_fill_rounded_rect(TermRenderer *renderer, int x, int y, int width, int height,
                                     int radius, uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha);
void term_renderer_draw_shadow_box(TermRenderer *renderer, int x, int y, int width, int height, int radius);
void term_renderer_draw_text(TermRenderer *renderer, int x, int y, const char *text,
                             uint8_t red, uint8_t green, uint8_t blue);
uint32_t *term_renderer_pixels(TermRenderer *renderer);

/* bind the renderer's drawing target to externally owned memory — typically
   the windowing system's presentation buffer — so rendering lands in the
   displayed surface with no copy. pass NULL to return to the private
   framebuffer. the caller must re-bind whenever the external memory is
   recreated (window resize) and must not free it while bound. */
bool term_renderer_set_external_pixels(TermRenderer *renderer, uint32_t *pixels, size_t stride_bytes);
size_t term_renderer_pitch(const TermRenderer *renderer);
int term_renderer_pixel_width(const TermRenderer *renderer);

/* damage accumulated since the last clear, as x/y/w/h int32 quads in surface
   pixel coordinates. the presenter pushes exactly these rectangles to the
   windowing system and then clears the region. */
unsigned term_renderer_damage_count(TermRenderer *renderer);
void term_renderer_damage_snapshot(TermRenderer *renderer, int32_t *out_xywh, unsigned capacity);
void term_renderer_damage_clear(TermRenderer *renderer);
int term_renderer_pixel_height(const TermRenderer *renderer);
int term_renderer_cell_width(const TermRenderer *renderer);
int term_renderer_cell_height(const TermRenderer *renderer);

#endif
