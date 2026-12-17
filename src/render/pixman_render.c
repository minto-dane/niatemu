#include "render/render.h"
#include "core/unicode.h"

#include <fcft/fcft.h>
#include <pixman.h>

#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <limits.h>
#include <string.h>

#define TILE_BUDGET (2u * 1024u * 1024u)

struct TermRenderer {
    bool ligatures;
    struct fcft_font *font;
    struct fcft_font *font_bold;
    struct fcft_font *font_italic;
    struct fcft_font *font_bold_italic;
    unsigned font_size;
    float font_scale;
    char font_family[128];
    char font_pattern[192];
    pixman_image_t *image;
    uint32_t *pixels;
    /* when non-NULL the renderer draws directly into this externally owned
       memory (the windowing system's presentation buffer) instead of the
       private framebuffer, making presentation zero-copy */
    uint32_t *external_pixels;
    size_t external_stride;
    int width;
    int height;
    int cell_width;
    unsigned pad_x;
    unsigned pad_y;
    int cell_height;
    int baseline;
    uint16_t columns;
    uint16_t rows;
    uint8_t default_foreground_rgb[3];
    uint8_t default_background_rgb[3];
    uint8_t cursor_rgb[3];
    uint8_t palette[256][3];
    TermCell *cell_cache;
    size_t cell_capacity;
    uint16_t cursor_cache[1024];
    bool row_blink[1024];
    /* FIFO atlas of fully composited, self-contained rows. Separate from
       presentation memory, which can be reclaimed or covered by overlays. */
    uint8_t *tiles;
    uint16_t tile_columns;
    unsigned tile_count;
    unsigned tile_next;
    unsigned tile_hint;
    bool tile_eligible;
    bool tile_spill[64];
    bool spills_down;
    int tile_y;
    bool cache_valid;
    uint16_t cache_scroll_offset;
    uint8_t cache_cursor_style;
    bool cache_cursor_visible;
    bool cache_cursor_blink;
    bool cache_reverse_video;
    const TermTerminal *cache_terminal;
    uint16_t cache_columns;
    uint16_t cache_rows;
    unsigned minimum_contrast_x10;
    int cache_origin_x;
    int cache_origin_y;
    int origin_x;
    int origin_y;
    bool reverse_video;
    bool blink_visible;
    bool cache_blink_visible;
    /* whether the last drawn frame contained any blinking cell or a
       blinking visible cursor — lets the blink timer skip scheduling a
       frame (and compositor commit) when the phase flip changes nothing */
    bool blink_cells_present;
    bool overlay_dirty;
    /* damage region in surface pixel coordinates, accumulated by every
       write operation below. the presenter pushes exactly these rects to
       the windowing system instead of the full window — at large window
       sizes the difference between a few changed rows and 12-33 MiB of
       per-frame copies is the dominant presentation cost. */
    pixman_region32_t damage;
    /* vertical extent of glyph ink actually written during the current
       redraw pass, in terminal row units (post-clip). rows outside the
       redraw set that receive ink must be pulled into the set and the
       pass repeated: their memory may have been reclaimed, and blending
       over it would produce visible corruption. inside the redraw set
       such blending is exact — every row restarts from OP_SRC fills, so
       any residue is either overwritten this same pass or blended over
       content rewritten moments ago, exactly as the pre-reclaim renderer
       behaved. rendering is idempotent under repetition because fills
       erase before blending. */
    bool ink_rows[1024];
    /* rows repainted by the most recent draw pass, for overlay compositing
       decisions made by the presenter after the draw (see
       term_renderer_row_redrawn) */
    bool last_redraw_rows[1024];
    /* while a terminal draw pass runs, per-cell and per-glyph damage is
       suppressed and one rectangle per redrawn text row is recorded at the
       end instead. the previous per-cell unions produced thousands of
       region operations (and heap churn inside pixman) per frame; the row
       granularity keeps the damage region tiny while still covering every
       pixel the pass can touch (the redraw set already includes neighboring
       rows for vertical glyph ink). */
    bool defer_cell_damage;
    /* shaped-run cache: shaping (HarfBuzz) dominates full-screen redraws at
       large grid sizes, but terminal rows are highly repetitive — identical
       text shaped with the same font always yields identical glyph arrays,
       so the arrays are cached by content hash and reused across rows and
       frames. Each run owns its glyphs independently of the font caches. */
    struct {
        uint64_t key;
        const struct fcft_font *font;
        struct fcft_text_run *run;
        size_t source_length;
        /* the hash is only a hint: a 64-bit fnv collision between two
           different runs would otherwise display the wrong glyphs.
           the source scalars are stored alongside and compared on hit */
        uint32_t *scalars;
    } run_cache[128];
};

static void warm_font_fallback(TermRenderer *renderer);
static struct fcft_font *font_for_attrs(TermRenderer *renderer, uint16_t attrs);

static pixman_color_t rgb_color(uint8_t r, uint8_t g, uint8_t b)
{
    return (pixman_color_t){
        .red = (uint16_t)(r * 257u),
        .green = (uint16_t)(g * 257u),
        .blue = (uint16_t)(b * 257u),
        .alpha = 0xffffu,
    };
}

static pixman_color_t dim_color(pixman_color_t color)
{
    color.red = (uint16_t)((color.red * 9u) / 16u);
    color.green = (uint16_t)((color.green * 9u) / 16u);
    color.blue = (uint16_t)((color.blue * 9u) / 16u);
    return color;
}

static pixman_color_t indexed_color(const TermRenderer *renderer, uint8_t index)
{
    return rgb_color(renderer->palette[index][0], renderer->palette[index][1], renderer->palette[index][2]);
}
static double contrast_channel_luminance(uint16_t value)
{
    double channel = (double)value / 65535.0;
    if (channel <= 0.04045) return channel / 12.92;
    double base = (channel + 0.055) / 1.055;
    return pow(base, 2.4);
}

static double contrast_luminance(pixman_color_t color)
{
    return 0.2126 * contrast_channel_luminance(color.red) +
           0.7152 * contrast_channel_luminance(color.green) +
           0.0722 * contrast_channel_luminance(color.blue);
}

static pixman_color_t apply_minimum_contrast(pixman_color_t foreground, pixman_color_t background,
                                             unsigned minimum_contrast_x10)
{
    if (minimum_contrast_x10 <= 10u) return foreground;
    double target = (double)minimum_contrast_x10 / 10.0;
    double bg_lum = contrast_luminance(background);
    double fg_lum = contrast_luminance(foreground);
    double lighter = fg_lum > bg_lum ? fg_lum : bg_lum;
    double darker = fg_lum > bg_lum ? bg_lum : fg_lum;
    if ((lighter + 0.05) / (darker + 0.05) >= target) return foreground;
    bool lighten = bg_lum < 0.179;
    for (unsigned step = 1; step <= 20u; step++) {
        double fraction = (double)step / 20.0;
        pixman_color_t adjusted;
        if (lighten) {
            adjusted.red = (uint16_t)((double)foreground.red + ((double)65535.0 - (double)foreground.red) * fraction);
            adjusted.green = (uint16_t)((double)foreground.green + ((double)65535.0 - (double)foreground.green) * fraction);
            adjusted.blue = (uint16_t)((double)foreground.blue + ((double)65535.0 - (double)foreground.blue) * fraction);
        } else {
            adjusted.red = (uint16_t)((double)foreground.red * (1.0 - fraction));
            adjusted.green = (uint16_t)((double)foreground.green * (1.0 - fraction));
            adjusted.blue = (uint16_t)((double)foreground.blue * (1.0 - fraction));
        }
        adjusted.alpha = foreground.alpha;
        fg_lum = contrast_luminance(adjusted);
        lighter = fg_lum > bg_lum ? fg_lum : bg_lum;
        darker = fg_lum > bg_lum ? bg_lum : fg_lum;
        if ((lighter + 0.05) / (darker + 0.05) >= target) return adjusted;
    }
    pixman_color_t fallback = lighten ? rgb_color(255, 255, 255) : rgb_color(0, 0, 0);
    fallback.alpha = foreground.alpha;
    return fallback;
}

static pixman_color_t resolve_color(const TermRenderer *renderer, TermColor color, bool foreground)
{
    if (color.kind == TERM_COLOR_INDEXED) {
        return indexed_color(renderer, color.index);
    }
    if (color.kind == TERM_COLOR_RGB) {
        return rgb_color(color.r, color.g, color.b);
    }
    const uint8_t *rgb;
    if (renderer->reverse_video) {
        rgb = foreground ? renderer->default_background_rgb : renderer->default_foreground_rgb;
    } else {
        rgb = foreground ? renderer->default_foreground_rgb : renderer->default_background_rgb;
    }
    return rgb_color(rgb[0], rgb[1], rgb[2]);
}

static bool allocate_image(TermRenderer *renderer)
{
    free(renderer->pixels);
    renderer->pixels = NULL;
    if (renderer->image != NULL) {
        pixman_image_unref(renderer->image);
        renderer->image = NULL;
    }

    renderer->width = (int)renderer->columns * renderer->cell_width + (int)(2u * renderer->pad_x);
    renderer->height = (int)renderer->rows * renderer->cell_height + (int)(2u * renderer->pad_y);
    /* the backing memory just changed: everything must be pushed once */
    pixman_region32_clear(&renderer->damage);
    pixman_region32_union_rect(&renderer->damage, &renderer->damage, 0, 0,
                               (unsigned)renderer->width, (unsigned)renderer->height);
    if (renderer->external_pixels != NULL) {
        /* zero-copy target: pixman references the external memory directly —
           no backing store is allocated here at all */
        renderer->image = pixman_image_create_bits(
            PIXMAN_a8r8g8b8,
            renderer->width,
            renderer->height,
            renderer->external_pixels,
            (int)renderer->external_stride);
        return renderer->image != NULL;
    }
    renderer->pixels = calloc((size_t)renderer->width * (size_t)renderer->height, sizeof(uint32_t));
    if (renderer->pixels == NULL) {
        return false;
    }
    renderer->image = pixman_image_create_bits(
        PIXMAN_a8r8g8b8,
        renderer->width,
        renderer->height,
        renderer->pixels,
        renderer->width * 4);
    return renderer->image != NULL;
}

/* direct pixel-writing helpers shared by the few paths that bypass pixman
   compositing: the write target is whichever memory is bound, and the row
   stride in pixels differs in external mode because surface pitches are
   aligned, not width*4 */
static inline uint32_t *renderer_target_pixels(const TermRenderer *renderer)
{
    return renderer->external_pixels != NULL ? renderer->external_pixels : renderer->pixels;
}

static inline size_t renderer_target_stride(const TermRenderer *renderer)
{
    return renderer->external_pixels != NULL
        ? renderer->external_stride / sizeof(uint32_t)
        : (size_t)renderer->width;
}

bool term_renderer_set_external_pixels(TermRenderer *renderer, uint32_t *pixels, size_t stride_bytes)
{
    if (renderer == NULL) return false;
    if (renderer->external_pixels == pixels &&
        (pixels == NULL || renderer->external_stride == stride_bytes)) {
        return true;
    }
    renderer->external_pixels = pixels;
    renderer->external_stride = stride_bytes;
    return allocate_image(renderer);
}

static const uint8_t default_palette[16][3] = {
    {0x00, 0x00, 0x00}, {0xcc, 0x00, 0x00}, {0x00, 0xcc, 0x00}, {0xcc, 0xcc, 0x00},
    {0x00, 0x00, 0xee}, {0xcc, 0x00, 0xcc}, {0x00, 0xcc, 0xcc}, {0xcc, 0xcc, 0xcc},
    {0x77, 0x77, 0x77}, {0xff, 0x00, 0x00}, {0x00, 0xff, 0x00}, {0xff, 0xff, 0x00},
    {0x5c, 0x5c, 0xff}, {0xff, 0x00, 0xff}, {0x00, 0xff, 0xff}, {0xff, 0xff, 0xff},
};

static void initialize_renderer_palette(TermRenderer *renderer)
{
    memcpy(renderer->palette, default_palette, sizeof(default_palette));
    static const uint8_t levels[6] = {0, 95, 135, 175, 215, 255};
    for (unsigned index = 16; index <= 231u; index++) {
        unsigned cube = index - 16u;
        renderer->palette[index][0] = levels[cube / 36u];
        renderer->palette[index][1] = levels[(cube / 6u) % 6u];
        renderer->palette[index][2] = levels[cube % 6u];
    }
    for (unsigned index = 232; index <= 255u; index++) {
        uint8_t level = (uint8_t)(8u + (index - 232u) * 10u);
        renderer->palette[index][0] = renderer->palette[index][1] = renderer->palette[index][2] = level;
    }
}

static void configure_style(TermRenderer *renderer, const TermRendererConfig *config)
{
    initialize_renderer_palette(renderer);
    if (config != NULL) {
        memcpy(renderer->default_foreground_rgb, config->foreground, sizeof(renderer->default_foreground_rgb));
        memcpy(renderer->default_background_rgb, config->background, sizeof(renderer->default_background_rgb));
        memcpy(renderer->palette, config->palette, sizeof(config->palette));
    } else {
        renderer->default_foreground_rgb[0] = renderer->default_foreground_rgb[1] = renderer->default_foreground_rgb[2] = 0xdd;
        renderer->default_background_rgb[0] = renderer->default_background_rgb[1] = renderer->default_background_rgb[2] = 0x00;
    }
    memcpy(renderer->cursor_rgb, renderer->default_foreground_rgb, sizeof(renderer->cursor_rgb));
    renderer->ligatures = config == NULL || config->ligatures;
    renderer->minimum_contrast_x10 = config != NULL ? config->minimum_contrast_x10 : 10u;
    renderer->pad_x = config != NULL ? config->padding_x : 0u;
    renderer->pad_y = config != NULL ? config->padding_y : 0u;
}

TermRenderer *term_renderer_new_configured(uint16_t columns, uint16_t rows, const TermRendererConfig *config)
{
    if (columns == 0 || rows == 0) {
        return NULL;
    }
    /* All renderers live on the UI thread. fcft owns process-wide locks
       and one FreeType library; reinitializing it for each zoom loses the
       previous library and resets locks used by still-live fonts. */
    static bool fonts_initialized;
    if (!fonts_initialized) {
        if (!fcft_init(FCFT_LOG_COLORIZE_NEVER, false, FCFT_LOG_CLASS_ERROR)) return NULL;
        if (atexit(fcft_fini) != 0) {
            fcft_fini();
            return NULL;
        }
        fonts_initialized = true;
    }

    TermRenderer *renderer = calloc(1, sizeof(*renderer));
    if (renderer == NULL) {
        return NULL;
    }
    configure_style(renderer, config);
    unsigned font_size = config != NULL ? config->font_size : 12u;
    if (font_size < 6u || font_size > 48u) font_size = 12u;
    renderer->font_size = font_size;
    if (config != NULL) {
        renderer->font_scale = config->font_scale;
        memcpy(renderer->font_family, config->font_family, sizeof(renderer->font_family));
    }
    const char *family = config != NULL && config->font_family[0] != '\0' ? config->font_family : "monospace";
    float scale = config != NULL ? config->font_scale : 0.0f;
    if (scale < 0.5f || scale > 4.0f) scale = 1.0f;
    unsigned raster_size = (unsigned)((float)font_size * scale + 0.5f);
    if (raster_size < 6u) raster_size = 6u;
    if (raster_size > 192u) raster_size = 192u;
    (void)snprintf(renderer->font_pattern, sizeof(renderer->font_pattern), "%s:size=%u", family, raster_size);
    const char *names[] = {renderer->font_pattern};
    renderer->font = fcft_from_name(1, names, NULL);
    if (renderer->font == NULL) {
        free(renderer);
        return NULL;
    }
    if (config == NULL || !config->lazy_fonts) {
        (void)font_for_attrs(renderer, TERM_ATTR_BOLD);
        (void)font_for_attrs(renderer, TERM_ATTR_ITALIC);
        (void)font_for_attrs(renderer, TERM_ATTR_BOLD | TERM_ATTR_ITALIC);
        warm_font_fallback(renderer);
    }

    /* Cell width must come from a half-width ASCII advance, not max_advance:
       CJK-primary fonts (selected by fontconfig under ja/zh/ko locales) report
       a full-width max_advance, which would double the cell width and break
       every layout metric. Measure 'M' and fall back to half of max_advance
       when even that looks full-width. */
    renderer->cell_width = renderer->font->max_advance.x > 0 ? renderer->font->max_advance.x : 8;
    const struct fcft_glyph *em = fcft_rasterize_char_utf32(renderer->font, 'M', FCFT_SUBPIXEL_DEFAULT);
    if (em != NULL && em->advance.x > 0) {
        renderer->cell_width = em->advance.x;
    } else if (renderer->font->max_advance.x > 16) {
        renderer->cell_width = renderer->font->max_advance.x / 2;
    }
    renderer->cell_height = renderer->font->height > 0 ? renderer->font->height : 16;
    renderer->baseline = renderer->font->ascent;
    renderer->blink_visible = true;
    renderer->columns = columns;
    renderer->rows = rows;
    renderer->cell_capacity = (size_t)columns * rows;
    renderer->cell_cache = calloc(renderer->cell_capacity, sizeof(TermCell));
    pixman_region32_init(&renderer->damage);
    if (renderer->cell_cache == NULL || !allocate_image(renderer)) {
        term_renderer_free(renderer);
        return NULL;
    }
    return renderer;
}

TermRenderer *term_renderer_new(uint16_t columns, uint16_t rows)
{
    return term_renderer_new_configured(columns, rows, NULL);
}


unsigned term_renderer_damage_count(TermRenderer *renderer)
{
    int n = 0;
    (void)pixman_region32_rectangles(&renderer->damage, &n);
    return (unsigned)n;
}

void term_renderer_damage_snapshot(TermRenderer *renderer, int32_t *out_xywh, unsigned capacity)
{
    int n = 0;
    pixman_box32_t *boxes = pixman_region32_rectangles(&renderer->damage, &n);
    unsigned count = (unsigned)n < capacity ? (unsigned)n : capacity;
    for (unsigned i = 0; i < count; i++) {
        out_xywh[i * 4 + 0] = boxes[i].x1;
        out_xywh[i * 4 + 1] = boxes[i].y1;
        out_xywh[i * 4 + 2] = boxes[i].x2 - boxes[i].x1;
        out_xywh[i * 4 + 3] = boxes[i].y2 - boxes[i].y1;
    }
}

void term_renderer_damage_clear(TermRenderer *renderer)
{
    pixman_region32_clear(&renderer->damage);
}

void term_renderer_end_zoom(TermZoomCache *cache)
{
    for (unsigned i = 0; i < 2; i++) {
        term_renderer_free(cache->recent[i]);
        cache->recent[i] = NULL;
    }
}

TermRenderer *term_renderer_prepare_zoom(TermZoomCache *cache, const TermRendererConfig *config)
{
    for (unsigned i = 0; i < 2; i++) {
        TermRenderer *r = cache->recent[i];
        if (r == NULL || r->font_size != config->font_size ||
            memcmp(&r->font_scale, &config->font_scale, sizeof(r->font_scale)) != 0 ||
            strcmp(r->font_family, config->font_family) != 0) continue;
        cache->recent[i] = cache->recent[1];
        cache->recent[1] = NULL;
        configure_style(r, config);
        return r;
    }
    return term_renderer_new_configured(1, 1, config);
}

void term_renderer_commit_zoom(TermZoomCache *cache, TermRenderer *next, TermRenderer *previous)
{
    /* Share one allocation across all sizes, never the old raster keys. */
    next->tiles = previous->tiles;
    previous->tiles = NULL;
    previous->tile_count = previous->tile_next = previous->tile_hint = 0;
    previous->cache_valid = false;
    previous->cache_terminal = NULL;
    if (previous->image != NULL) pixman_image_unref(previous->image);
    previous->image = NULL;
    previous->external_pixels = NULL;
    previous->external_stride = 0;
    free(previous->pixels);
    previous->pixels = NULL;
    /* Don't keep large grids or high-DPI glyph sets around for reversals. */
    if (previous->cell_capacity > 16384 || previous->cell_height > 64) {
        term_renderer_free(previous);
        return;
    }
    term_renderer_free(cache->recent[1]);
    cache->recent[1] = cache->recent[0];
    cache->recent[0] = previous;
}

void term_renderer_free(TermRenderer *renderer)
{
    if (renderer == NULL) {
        return;
    }
    if (renderer->image != NULL) {
        pixman_image_unref(renderer->image);
    }
    if (renderer->font_bold_italic != NULL) fcft_destroy(renderer->font_bold_italic);
    if (renderer->font_italic != NULL) fcft_destroy(renderer->font_italic);
    if (renderer->font_bold != NULL) fcft_destroy(renderer->font_bold);
    if (renderer->font != NULL) fcft_destroy(renderer->font);
    for (unsigned i = 0; i < 128u; i++) {
        fcft_text_run_destroy(renderer->run_cache[i].run);
        free(renderer->run_cache[i].scalars);
    }
    pixman_region32_fini(&renderer->damage);
    free(renderer->pixels);
    free(renderer->cell_cache);
    free(renderer->tiles);
    free(renderer);
}

void term_renderer_set_color_state(TermRenderer *renderer, const uint8_t foreground[3],
                                   const uint8_t background[3], const uint8_t cursor[3],
                                   const uint8_t (*palette)[3])
{
    if (renderer == NULL) return;
    if (foreground != NULL) memcpy(renderer->default_foreground_rgb, foreground, 3);
    if (background != NULL) memcpy(renderer->default_background_rgb, background, 3);
    if (cursor != NULL) memcpy(renderer->cursor_rgb, cursor, 3);
    if (palette != NULL) memcpy(renderer->palette, palette, sizeof(renderer->palette));
    renderer->tile_count = renderer->tile_next = renderer->tile_hint = 0;
    term_renderer_invalidate(renderer);
}

void term_renderer_invalidate(TermRenderer *renderer)
{
    if (renderer != NULL) {
        renderer->cache_valid = false;
    }
}

bool term_renderer_row_redrawn(const TermRenderer *renderer, uint16_t row)
{
    if (renderer == NULL || row >= 1024u) return true;
    return renderer->last_redraw_rows[row];
}

void term_renderer_set_blink_visible(TermRenderer *renderer, bool visible)
{
    /* deliberately no cache invalidation here: blink state only affects rows
       containing TERM_ATTR_BLINK cells plus the cursor row, and the draw
       pass detects exactly those (see draw_scrolled_viewport). invalidating
       the whole cache — the previous behavior — redrew every row on every
       cursor blink toggle, which is the dominant cost of an idle terminal. */
    if (renderer == NULL) return;
    renderer->blink_visible = visible;
}

bool term_renderer_blink_active(const TermRenderer *renderer)
{
    if (renderer == NULL) return false;
    return renderer->blink_cells_present ||
           (renderer->cache_valid && renderer->cache_cursor_visible && renderer->cache_cursor_blink);
}

bool term_renderer_resize(TermRenderer *renderer, uint16_t columns, uint16_t rows)
{
    if (renderer == NULL || columns == 0 || rows == 0) {
        return false;
    }
    if (renderer->columns == columns && renderer->rows == rows) {
        renderer->cache_valid = false;
        if (renderer->image != NULL &&
            renderer->width == (int)columns * renderer->cell_width + (int)(2u * renderer->pad_x) &&
            renderer->height == (int)rows * renderer->cell_height + (int)(2u * renderer->pad_y)) return true;
        return allocate_image(renderer);
    }
    /* Invalidating forces a complete redraw, so a nearby resize can
       repack the live grid into the same buffer without copying rows. */
    size_t count = (size_t)columns * rows;
    if (count > renderer->cell_capacity || renderer->cell_capacity > count * 2u) {
        size_t capacity = count + count / 4u;
        TermCell *cells = calloc(capacity, sizeof(*cells));
        if (cells == NULL) return false;
        free(renderer->cell_cache);
        renderer->cell_cache = cells;
        renderer->cell_capacity = capacity;
    }
    renderer->columns = columns;
    renderer->rows = rows;
    renderer->cache_valid = false;
    return allocate_image(renderer);
}

static void warm_font_fallback(TermRenderer *renderer)
{
    static const uint32_t scalars[] = {
        'a', 0x00e9, 0x3042, 0x6f22, 0x1f600,
    };
    for (size_t i = 0; i < sizeof(scalars) / sizeof(scalars[0]); i++) {
        (void)fcft_rasterize_char_utf32(renderer->font, scalars[i], FCFT_SUBPIXEL_DEFAULT);
    }
    static const uint32_t emoji_cluster[] = {0x1f469, 0x200d, 0x1f4bb};
    (void)fcft_rasterize_grapheme_utf32(renderer->font, 3, emoji_cluster, FCFT_SUBPIXEL_DEFAULT);
}

static void ink_track(TermRenderer *renderer, int surface_y, int height)
{
    if (height <= 0 || !renderer->defer_cell_damage) return;
    int top_row = (surface_y - renderer->origin_y) / renderer->cell_height;
    int bottom_row = (surface_y - renderer->origin_y + height - 1) / renderer->cell_height;
    if (top_row < 0) top_row = 0;
    if (bottom_row > 1023) bottom_row = 1023;
    for (int i = top_row; i <= bottom_row; i++) renderer->ink_rows[i] = true;
}

static void damage_add(TermRenderer *renderer, int x, int y, int width, int height)
{
    if (width <= 0 || height <= 0 || renderer->defer_cell_damage) return;
    /* The strip and padding were already marked before drawing their
       buttons and text. Unioning every stroke can allocate a temporary
       region even when it contributes no pixels. */
    if (x > INT32_MAX - width || y > INT32_MAX - height) return;
    pixman_box32_t box = {x, y, x + width, y + height};
    if (pixman_region32_contains_rectangle(&renderer->damage, &box) == PIXMAN_REGION_IN) return;
    pixman_region32_union_rect(&renderer->damage, &renderer->damage, x, y,
                               (unsigned)width, (unsigned)height);
}

static void fill_cell(TermRenderer *renderer, int x, int y, int width, int height, pixman_color_t color)
{
    int fx = x + renderer->origin_x;
    int fy = y + renderer->origin_y;
    if (width <= 0 || height <= 0) return;
    if (fx >= INT16_MIN && fx <= INT16_MAX && fy >= INT16_MIN && fy <= INT16_MAX &&
        width <= UINT16_MAX && height <= UINT16_MAX) {
        pixman_rectangle16_t rect = {
            .x = (int16_t)fx,
            .y = (int16_t)fy,
            .width = (uint16_t)width,
            .height = (uint16_t)height,
        };
        pixman_image_fill_rectangles(PIXMAN_OP_SRC, renderer->image, &color, 1, &rect);
        damage_add(renderer, fx, fy, width, height);
        return;
    }
    /* pixman_image_fill_rectangles is inherently 16-bit: beyond 32767px the
       casts would wrap and paint at mirrored positions. fall back to direct
       pixel writes for surfaces that exceed what the pixman fill API can
       represent (x11 itself caps window dimensions at 32767, so this path
       exists for correctness, not reachability) */
    int cx = fx < 0 ? 0 : fx;
    int cy = fy < 0 ? 0 : fy;
    int ex = fx + width > renderer->width ? renderer->width : fx + width;
    int ey = fy + height > renderer->height ? renderer->height : fy + height;
    if (cx >= ex || cy >= ey) return;
    damage_add(renderer, cx, cy, ex - cx, ey - cy);
    ink_track(renderer, cy, ey - cy);
    uint32_t packed = 0xff000000u |
        ((uint32_t)(color.red >> 8u) << 16u) |
        ((uint32_t)(color.green >> 8u) << 8u) |
        (uint32_t)(color.blue >> 8u);
    for (int row = cy; row < ey; row++) {
        uint32_t *pixel = renderer_target_pixels(renderer) + (size_t)row * renderer_target_stride(renderer) + (size_t)cx;
        for (int column = cx; column < ex; column++) pixel[column - cx] = packed;
    }
}

static struct fcft_font *font_for_attrs(TermRenderer *renderer, uint16_t attrs)
{
    bool bold = (attrs & TERM_ATTR_BOLD) != 0;
    bool italic = (attrs & TERM_ATTR_ITALIC) != 0;
    if (!bold && !italic) return renderer->font;
    struct fcft_font **slot = bold && italic ? &renderer->font_bold_italic :
                              bold ? &renderer->font_bold : &renderer->font_italic;
    if (*slot == NULL) {
        const char *names[] = {renderer->font_pattern};
        const char *style = bold && italic ? "weight=bold:slant=italic" :
                            bold ? "weight=bold" : "slant=italic";
        *slot = fcft_from_name(1, names, style);
        if (*slot == NULL) {
            struct fcft_font *fallback = bold && italic ? font_for_attrs(renderer, TERM_ATTR_BOLD) : renderer->font;
            *slot = fcft_clone(fallback);
        }
    }
    return *slot;
}

static void fill_pattern_line(TermRenderer *renderer, int x, int y, int width, int thickness,
                              pixman_color_t color, int on, int off)
{
    for (int position = 0; position < width;) {
        int segment = on;
        if (position + segment > width) segment = width - position;
        fill_cell(renderer, x + position, y, segment, thickness, color);
        position += on + off;
    }
}

static void draw_underline(TermRenderer *renderer, const TermCell *cell, int x, int y,
                           int width, pixman_color_t color)
{
    int thickness = renderer->font->underline.thickness > 0 ? renderer->font->underline.thickness : 1;
    int base_y = y + renderer->baseline + renderer->font->underline.position;
    uint16_t attrs = cell->attrs;
    if ((attrs & TERM_ATTR_UNDERLINE_DOUBLE) != 0) {
        fill_cell(renderer, x, base_y, width, thickness, color);
        fill_cell(renderer, x, base_y + thickness + 1, width, thickness, color);
    } else if ((attrs & TERM_ATTR_UNDERLINE_CURLY) != 0) {
        int segment = renderer->cell_width / 3 > 0 ? renderer->cell_width / 3 : 1;
        for (int position = 0; position < width; position += segment) {
            int offset = (position / segment) % 2 == 0 ? 0 : thickness;
            fill_cell(renderer, x + position, base_y + offset,
                      position + segment > width ? width - position : segment, thickness, color);
        }
    } else if ((attrs & TERM_ATTR_UNDERLINE_DOTTED) != 0) {
        fill_pattern_line(renderer, x, base_y, width, thickness, color, thickness, thickness * 2);
    } else if ((attrs & TERM_ATTR_UNDERLINE_DASHED) != 0) {
        fill_pattern_line(renderer, x, base_y, width, thickness, color, thickness * 4, thickness * 2);
    } else {
        fill_cell(renderer, x, base_y, width, thickness, color);
    }
}

#if (defined(__SSE2__) || defined(__ARM_NEON)) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ && \
    (defined(__clang__) || (defined(__GNUC__) && __GNUC__ >= 12))
#define RENDER_VECTOR_A8 1
typedef uint8_t Bytes4 __attribute__((vector_size(4)));
typedef uint8_t Bytes8 __attribute__((vector_size(8)));
typedef uint16_t Channels8 __attribute__((vector_size(16)));

/* Two BGRA pixels per 128-bit vector (SSE2 / NEON). The largest intermediate
   is 255*255 + 128 + 254 = 65407, so the scalar rounding fits in 16 bits.
   Fixed-size memcpy permits unaligned masks and keeps ASan checks intact. */
static inline void blend_pair(uint32_t *dst, Channels8 color, Bytes8 coverage)
{
    Bytes8 pixels;
    memcpy(&pixels, dst, sizeof(pixels));
    Channels8 old = __builtin_convertvector(pixels, Channels8);
    Channels8 a = __builtin_convertvector(coverage, Channels8);
    Channels8 t = color * a + old * (255u - a) + 128u;
    pixels = __builtin_convertvector((t + (t >> 8)) >> 8, Bytes8);
    memcpy(dst, &pixels, sizeof(pixels));
}
#else
#define RENDER_VECTOR_A8 0
#endif

/* fast path for grayscale glyphs: blend the 8-bit alpha coverage mask into
   the framebuffer directly. profiling at very large grid sizes showed the
   generic path — a solid-fill allocation plus a tiny pixman composite per
   glyph — costs over a microsecond per cell, so a full-screen redraw at
   16K-class resolutions took seconds. straight-line alpha blending of the
   same data is mathematically identical for PIXMAN_OP_OVER with a solid
   source and an a8 mask, and avoids all per-glyph allocation and dispatch
   overhead. */
static void composite_glyph_direct(TermRenderer *renderer, uint8_t fr, uint8_t fg_channel, uint8_t fb,
                                   pixman_image_t *mask, int dx, int dy)
{
    pixman_format_code_t format = pixman_image_get_format(mask);
    if (format != PIXMAN_a8) {
        return;
    }
    uint8_t *bits = (uint8_t *)pixman_image_get_data(mask);
    int stride = pixman_image_get_stride(mask);
    int width = pixman_image_get_width(mask);
    int height = pixman_image_get_height(mask);
    int src_x = 0;
    int src_y = 0;
    if (dx < 0) { src_x = -dx; width += dx; dx = 0; }
    if (dy < 0) { src_y = -dy; height += dy; dy = 0; }
    if (dx + width > renderer->width) width = renderer->width - dx;
    if (dy + height > renderer->height) height = renderer->height - dy;
    if (width <= 0 || height <= 0) {
        return;
    }
    damage_add(renderer, dx, dy, width, height);
    ink_track(renderer, dy, height);
    for (int row = 0; row < height; row++) {
        const uint8_t *alpha = bits + (size_t)(src_y + row) * (size_t)stride + (size_t)src_x;
        uint32_t *pixel = renderer_target_pixels(renderer) + (size_t)(dy + row) * renderer_target_stride(renderer) + (size_t)dx;
        int column = 0;
#if RENDER_VECTOR_A8
        Channels8 color = {fb, fg_channel, fr, 255, fb, fg_channel, fr, 255};
        for (; column <= width - 4; column += 4) {
            Bytes4 a;
            memcpy(&a, alpha + column, sizeof(a));
            blend_pair(pixel + column, color, __builtin_shufflevector(a, a, 0,0,0,0,1,1,1,1));
            blend_pair(pixel + column + 2, color, __builtin_shufflevector(a, a, 2,2,2,2,3,3,3,3));
        }
#endif
        for (; column < width; column++) {
            unsigned a = alpha[column];
            if (a != 0) {
                uint32_t old = pixel[column];
                unsigned inv = 255u - a;
                unsigned oa = (old >> 24u) & 0xffu;
                unsigned or_ = (old >> 16u) & 0xffu;
                unsigned og = (old >> 8u) & 0xffu;
                unsigned ob = old & 0xffu;
                unsigned tr = fr * a + or_ * inv + 128u;
                unsigned tg = fg_channel * a + og * inv + 128u;
                unsigned tb = fb * a + ob * inv + 128u;
                unsigned ta = a * 255u + oa * inv + 128u;
                unsigned nr = (tr + (tr >> 8u)) >> 8u;
                unsigned ng = (tg + (tg >> 8u)) >> 8u;
                unsigned nb = (tb + (tb >> 8u)) >> 8u;
                unsigned na = (ta + (ta >> 8u)) >> 8u;
                pixel[column] = ((uint32_t)na << 24u) | ((uint32_t)nr << 16u) |
                                ((uint32_t)ng << 8u) | (uint32_t)nb;
            }
        }
    }
}

/* LCD subpixel variant of the direct compositor: the mask carries per-channel
   coverage in its r/g/b bytes (fcft marks it component-alpha). blending each
   channel with its own coverage is mathematically the same operation
   PIXMAN_OP_OVER performs with a component-alpha mask. the terminal surface
   is opaque, so the destination alpha stays at maximum. */
static void composite_glyph_direct_lcd(TermRenderer *renderer, uint8_t fr, uint8_t fg_channel, uint8_t fb,
                                       pixman_image_t *mask, int dx, int dy)
{
    uint32_t *bits = (uint32_t *)pixman_image_get_data(mask);
    int stride = pixman_image_get_stride(mask) / 4;
    int width = pixman_image_get_width(mask);
    int height = pixman_image_get_height(mask);
    int src_x = 0;
    int src_y = 0;
    if (dx < 0) { src_x = -dx; width += dx; dx = 0; }
    if (dy < 0) { src_y = -dy; height += dy; dy = 0; }
    if (dx + width > renderer->width) width = renderer->width - dx;
    if (dy + height > renderer->height) height = renderer->height - dy;
    if (width <= 0 || height <= 0) {
        return;
    }
    damage_add(renderer, dx, dy, width, height);
    ink_track(renderer, dy, height);
    for (int row = 0; row < height; row++) {
        const uint32_t *coverage = bits + (size_t)(src_y + row) * (size_t)stride + (size_t)src_x;
        uint32_t *pixel = renderer_target_pixels(renderer) + (size_t)(dy + row) * renderer_target_stride(renderer) + (size_t)dx;
        for (int column = 0; column < width; column++) {
            uint32_t cov = coverage[column];
            if (cov != 0) {
                unsigned cr = (cov >> 16u) & 0xffu;
                unsigned cg = (cov >> 8u) & 0xffu;
                unsigned cb = cov & 0xffu;
                uint32_t old = pixel[column];
                unsigned or_ = (old >> 16u) & 0xffu;
                unsigned og = (old >> 8u) & 0xffu;
                unsigned ob = old & 0xffu;
                unsigned tr = fr * cr + or_ * (255u - cr) + 128u;
                unsigned tg = fg_channel * cg + og * (255u - cg) + 128u;
                unsigned tb = fb * cb + ob * (255u - cb) + 128u;
                unsigned nr = (tr + (tr >> 8u)) >> 8u;
                unsigned ng = (tg + (tg >> 8u)) >> 8u;
                unsigned nb = (tb + (tb >> 8u)) >> 8u;
                pixel[column] = 0xff000000u | ((uint32_t)nr << 16u) |
                                ((uint32_t)ng << 8u) | (uint32_t)nb;
            }
        }
    }
}

static void composite_glyph(TermRenderer *renderer, pixman_color_t foreground,
                            const struct fcft_glyph *glyph, int x, int y)
{
    if (glyph == NULL || glyph->pix == NULL) {
        return;
    }
    if (renderer->tile_eligible) {
        int left = x + glyph->x;
        int top = y + renderer->baseline - glyph->y - renderer->tile_y;
        if (left < 0 || top < 0 || left + glyph->width > renderer->tile_columns * renderer->cell_width ||
            top + glyph->height > 2 * renderer->cell_height) renderer->tile_eligible = false;
        else if (top + glyph->height > renderer->cell_height) renderer->spills_down = true;
    }
    if (glyph->is_color_glyph) {
        int dgx = x + renderer->origin_x + glyph->x;
        int dgy = y + renderer->origin_y + renderer->baseline - glyph->y;
        pixman_image_composite32(
            PIXMAN_OP_OVER,
            glyph->pix,
            NULL,
            renderer->image,
            0, 0,
            0, 0,
            dgx,
            dgy,
            glyph->width,
            glyph->height);
        damage_add(renderer, dgx, dgy, glyph->width, glyph->height);
        ink_track(renderer, dgy, glyph->height);
        return;
    }
    int dest_x = x + renderer->origin_x + glyph->x;
    int dest_y = y + renderer->origin_y + renderer->baseline - glyph->y;
    pixman_format_code_t mask_format = pixman_image_get_format(glyph->pix);
    if (mask_format == PIXMAN_a8) {
        composite_glyph_direct(renderer,
                               (uint8_t)(foreground.red / 257u),
                               (uint8_t)(foreground.green / 257u),
                               (uint8_t)(foreground.blue / 257u),
                               glyph->pix, dest_x, dest_y);
        return;
    }
    if (mask_format == PIXMAN_x8r8g8b8 && pixman_image_get_component_alpha(glyph->pix)) {
        composite_glyph_direct_lcd(renderer,
                                   (uint8_t)(foreground.red / 257u),
                                   (uint8_t)(foreground.green / 257u),
                                   (uint8_t)(foreground.blue / 257u),
                                   glyph->pix, dest_x, dest_y);
        return;
    }
    pixman_image_t *fg = pixman_image_create_solid_fill(&foreground);
    if (fg == NULL) {
        return;
    }
    pixman_image_composite32(
        PIXMAN_OP_OVER,
        fg,
        glyph->pix,
        renderer->image,
        0, 0,
        0, 0,
        dest_x,
        dest_y,
        glyph->width,
        glyph->height);
    pixman_image_unref(fg);
}

/* Only the UI thread accesses these fonts. Borrowed glyphs never survive
   a cell draw. Reduce entry limits for large HiDPI rasters. */
static void trim_glyphs(struct fcft_font *font)
{
    size_t height = font->height > 0 ? (size_t)font->height : 1u;
    size_t limit = 4u * 1024u * 1024u / height / height;
    if (limit > 4096u) limit = 4096u;
    if (limit < 128u) limit = 128u;
    fcft_trim_grid_cache(font, limit, limit / 4u);
}

/* ---- geometric cell symbols -------------------------------------------
   A monospace cell is the terminal's coordinate system: every glyph must
   fit its cell, and graphics characters must land on the same integer
   pixels in every neighboring cell or plots and frames tear, crush and
   flicker. Fonts routinely provide these at a different aspect (a CJK
   face draws box glyphs fullwidth), so braille, box drawing and block
   elements are drawn geometrically here instead of trusting the face.
   All coordinates are cell-local integers; nothing spills into neighbors. */

enum {
    BOX_NONE = 0,
    BOX_LIGHT = 1,
    BOX_HEAVY = 2,
    BOX_DOUBLE = 3,
};

/* arm styles for U+2500..U+257F, two bits per direction in the order up,
   down, left, right (see the enum above). 0xff marks the dash, arc and
   diagonal forms drawn by dedicated code. Derived from the Unicode
   character names so heavy/light/double mixtures match the standard. */
static const uint8_t box_arms[128] = {
    0x50u, 0xa0u, 0x05u, 0x0au,
    0xffu, 0xffu, 0xffu, 0xffu,
    0xffu, 0xffu, 0xffu, 0xffu,
    0x44u, 0x84u, 0x48u, 0x88u,
    0x14u, 0x24u, 0x18u, 0x28u,
    0x41u, 0x81u, 0x42u, 0x82u,
    0x11u, 0x21u, 0x12u, 0x22u,
    0x45u, 0x85u, 0x46u, 0x49u,
    0x4au, 0x86u, 0x89u, 0x8au,
    0x15u, 0x25u, 0x16u, 0x19u,
    0x1au, 0x26u, 0x29u, 0x2au,
    0x54u, 0x64u, 0x94u, 0xa4u,
    0x58u, 0x68u, 0x98u, 0xa8u,
    0x51u, 0x61u, 0x91u, 0xa1u,
    0x52u, 0x62u, 0x92u, 0xa2u,
    0x55u, 0x65u, 0x95u, 0xa5u,
    0x56u, 0x59u, 0x5au, 0x66u,
    0x96u, 0x69u, 0x99u, 0xa6u,
    0xa9u, 0x6au, 0x9au, 0xaau,
    0xffu, 0xffu, 0xffu, 0xffu,
    0xf0u, 0x0fu, 0xc4u, 0x4cu,
    0xccu, 0x34u, 0x1cu, 0x3cu,
    0xc1u, 0x43u, 0xc3u, 0x31u,
    0x13u, 0x33u, 0xc5u, 0x4fu,
    0xcfu, 0x35u, 0x1fu, 0x3fu,
    0xf4u, 0x5cu, 0xfcu, 0xf1u,
    0x53u, 0xf3u, 0xf5u, 0x5fu,
    0xffu, 0xffu, 0xffu, 0xffu,
    0xffu, 0xffu, 0xffu, 0xffu,
    0x10u, 0x01u, 0x40u, 0x04u,
    0x20u, 0x02u, 0x80u, 0x08u,
    0x90u, 0x09u, 0x60u, 0x06u,
};

static bool cell_symbol_custom(uint32_t scalar)
{
    return (scalar >= 0x2500u && scalar <= 0x259fu) ||
           (scalar >= 0x2800u && scalar <= 0x28ffu);
}

/* line width scale: one pixel at the 15px reference cell, growing with
   the cell while staying narrow enough for the double-line gap */
static int box_unit(int cell_width, int cell_height)
{
    int unit = cell_height / 15;
    int cap = cell_width / 4;
    if (cap < 1) cap = 1;
    if (unit > cap) unit = cap;
    if (unit < 1) unit = 1;
    return unit;
}

/* One arm of a box-drawing cell. positive selects the right/down side.
   reach extends the arm across a double perpendicular stroke so corners
   and crossings stay connected. */
static void draw_box_arm(TermRenderer *renderer, int x, int y, int style,
                         bool horizontal, bool positive, int reach,
                         int cell_width, int cell_height, int unit,
                         pixman_color_t color)
{
    int along = horizontal ? cell_width : cell_height;
    int across = horizontal ? cell_height : cell_width;
    int along_center = (along - unit) / 2;
    int across_center = (across - unit) / 2;
    int start = positive ? along_center - reach : 0;
    int end = positive ? along : along_center + reach + unit;
    if (start < 0) start = 0;
    if (end > along) end = along;
    if (start >= end) return;
    if (style == BOX_DOUBLE) {
        int offset = 2 * unit;
        for (int side = 0; side < 2; side++) {
            int line = across_center + (side == 0 ? -offset : offset);
            if (line < 0 || line >= across) continue;
            if (horizontal) fill_cell(renderer, x + start, y + line, end - start, unit, color);
            else fill_cell(renderer, x + line, y + start, unit, end - start, color);
        }
        return;
    }
    int thickness = style == BOX_HEAVY ? 2 * unit : unit;
    int line = style == BOX_HEAVY ? (across - thickness) / 2 : across_center;
    if (horizontal) fill_cell(renderer, x + start, y + line, end - start, thickness, color);
    else fill_cell(renderer, x + line, y + start, thickness, end - start, color);
}

static void draw_box_dashes(TermRenderer *renderer, int x, int y, int length,
                            bool vertical, int thickness, int dash_count,
                            pixman_color_t color)
{
    int on = length / (2 * dash_count - 1);
    if (on < 1) on = 1;
    int off = dash_count > 1 ? (length - dash_count * on) / (dash_count - 1) : length;
    if (off < 1) off = 1;
    for (int position = 0; position < length; position += on + off) {
        int segment = length - position < on ? length - position : on;
        if (vertical) fill_cell(renderer, x, y + position, thickness, segment, color);
        else fill_cell(renderer, x + position, y, segment, thickness, color);
    }
}

/* quarter-ellipse corner: the curve starts at the cell edge on both axes
   so it joins the straight neighbors, and rows are bridged horizontally
   so the staircase stays connected. */
static void draw_box_arc(TermRenderer *renderer, int x, int y, bool right, bool down,
                         int cell_width, int cell_height, int unit, pixman_color_t color)
{
    int cx = (cell_width - unit) / 2;
    int cy = (cell_height - unit) / 2;
    int rx = right ? cell_width - 1 - cx : cx;
    int ry = down ? cell_height - 1 - cy : cy;
    int previous = -1;
    for (int step = 0; step <= ry; step++) {
        double t = ry > 0 ? (double)step / (double)ry : 1.0;
        int offset = (int)((double)rx * sqrt(1.0 - t * t) + 0.5);
        int column = cx + (right ? offset : -offset);
        int row = cy + (down ? step : -step);
        if (row < 0 || row >= cell_height) continue;
        int first = previous >= 0 && previous < column ? previous : column;
        int last = previous >= 0 && previous > column ? previous : column;
        fill_cell(renderer, x + first, y + row, last - first + unit, unit, color);
        previous = column;
    }
}

static void draw_box_diagonal(TermRenderer *renderer, int x, int y, bool rising,
                              int cell_width, int cell_height, int unit, pixman_color_t color)
{
    int dx = cell_width - 1;
    int dy = cell_height - 1;
    int steps = dx > dy ? dx : dy;
    if (steps <= 0) {
        fill_cell(renderer, x, y, unit, unit, color);
        return;
    }
    for (int i = 0; i <= steps; i++) {
        int px = (i * dx + steps / 2) / steps;
        int py = (i * dy + steps / 2) / steps;
        if (rising) py = dy - py;
        fill_cell(renderer, x + px, y + py, unit, unit, color);
    }
}

static void draw_box_cell(TermRenderer *renderer, uint32_t scalar, int x, int y,
                          int cell_width, int cell_height, pixman_color_t color)
{
    int unit = box_unit(cell_width, cell_height);
    int cx = (cell_width - unit) / 2;
    int cy = (cell_height - unit) / 2;
    if ((scalar >= 0x2504u && scalar <= 0x250bu) ||
        (scalar >= 0x254cu && scalar <= 0x254fu)) {
        int index = scalar <= 0x250bu ? (int)(scalar - 0x2504u) : (int)(scalar - 0x254cu) + 8;
        bool vertical = (index & 2) != 0;
        bool heavy = (index & 1) != 0;
        int dash_count = index < 8 ? (index < 4 ? 3 : 4) : 2;
        int thickness = heavy ? 2 * unit : unit;
        int across = vertical ? cell_width : cell_height;
        int offset = heavy ? (across - thickness) / 2 : (vertical ? cx : cy);
        draw_box_dashes(renderer,
                        x + (vertical ? offset : 0), y + (vertical ? 0 : offset),
                        vertical ? cell_height : cell_width, vertical,
                        thickness, dash_count, color);
        return;
    }
    if (scalar >= 0x256du && scalar <= 0x2570u) {
        draw_box_arc(renderer, x, y,
                     scalar == 0x256du || scalar == 0x2570u,
                     scalar == 0x256du || scalar == 0x256eu,
                     cell_width, cell_height, unit, color);
        return;
    }
    if (scalar >= 0x2571u && scalar <= 0x2573u) {
        if (scalar != 0x2572u) draw_box_diagonal(renderer, x, y, true, cell_width, cell_height, unit, color);
        if (scalar != 0x2571u) draw_box_diagonal(renderer, x, y, false, cell_width, cell_height, unit, color);
        return;
    }
    uint8_t arms = box_arms[scalar - 0x2500u];
    int up = (int)(arms & 3u);
    int down = (int)(arms >> 2) & 3;
    int left = (int)(arms >> 4) & 3;
    int right = (int)(arms >> 6) & 3;
    int horizontal_reach = (up == BOX_DOUBLE || down == BOX_DOUBLE) ? 2 * unit : 0;
    int vertical_reach = (left == BOX_DOUBLE || right == BOX_DOUBLE) ? 2 * unit : 0;
    if (up != BOX_NONE) draw_box_arm(renderer, x, y, up, false, false, vertical_reach, cell_width, cell_height, unit, color);
    if (down != BOX_NONE) draw_box_arm(renderer, x, y, down, false, true, vertical_reach, cell_width, cell_height, unit, color);
    if (left != BOX_NONE) draw_box_arm(renderer, x, y, left, true, false, horizontal_reach, cell_width, cell_height, unit, color);
    if (right != BOX_NONE) draw_box_arm(renderer, x, y, right, true, true, horizontal_reach, cell_width, cell_height, unit, color);
}

/* 2x4 dot grid on integer positions, spread over the full cell height and
   symmetric across the width: the graph plot needs every dot the same size
   at stable positions, not the face's idea of braille metrics. */
static void draw_braille_cell(TermRenderer *renderer, uint32_t scalar, int x, int y,
                              int cell_width, int cell_height, pixman_color_t color)
{
    unsigned bits = scalar - 0x2800u;
    if (bits == 0) return;
    int dot_width = (cell_width + 1) / 4;
    if (dot_width < 1) dot_width = 1;
    int dot_height = (cell_height + 1) / 8;
    if (dot_height < 1) dot_height = 1;
    int gap = (cell_width - 2 * dot_width) / 3;
    if (gap < 0) gap = 0;
    int columns[2] = {gap, cell_width - gap - dot_width};
    for (int column = 0; column < 2; column++) {
        for (int row = 0; row < 4; row++) {
            unsigned bit = column == 0
                ? (row < 3 ? 1u << (unsigned)row : 1u << 6u)
                : (row < 3 ? 1u << (unsigned)(row + 3) : 1u << 7u);
            if ((bits & bit) == 0) continue;
            int row_y = (row * (cell_height - dot_height) + 1) / 3;
            fill_cell(renderer, x + columns[column], y + row_y, dot_width, dot_height, color);
        }
    }
}

static int block_eighths(int numerator, int size)
{
    return (numerator * size + 4) / 8;
}

static void draw_shade_cell(TermRenderer *renderer, uint32_t scalar, int x, int y,
                            int cell_width, int cell_height, pixman_color_t color)
{
    unsigned target = scalar == 0x2591 ? 1u : scalar == 0x2592 ? 2u : 3u;
    uint32_t packed = 0xff000000u |
        ((uint32_t)(color.red >> 8u) << 16u) |
        ((uint32_t)(color.green >> 8u) << 8u) |
        (uint32_t)(color.blue >> 8u);
    for (int row = 0; row < cell_height; row++) {
        int py = y + row;
        if (py < 0 || py >= renderer->height) continue;
        uint32_t *pixels = renderer_target_pixels(renderer) + (size_t)py * renderer_target_stride(renderer);
        int ay = (renderer->origin_y + py) & 1;
        for (int column = 0; column < cell_width; column++) {
            int px = x + column;
            if (px < 0 || px >= renderer->width) continue;
            int ax = (renderer->origin_x + px) & 1;
            /* ordered 2x2 dither ranks: (0,0)=0 (1,1)=1 (0,1)=2 (1,0)=3 */
            unsigned rank = (unsigned)(ax == ay ? (ax != 0 ? 1 : 0) : (ax != 0 ? 3 : 2));
            if (rank < target) pixels[px] = packed;
        }
    }
    damage_add(renderer, x, y, cell_width, cell_height);
}

static void draw_block_cell(TermRenderer *renderer, uint32_t scalar, int x, int y,
                            int cell_width, int cell_height, pixman_color_t color)
{
    if (scalar >= 0x2591u && scalar <= 0x2593u) {
        draw_shade_cell(renderer, scalar, x, y, cell_width, cell_height, color);
        return;
    }
    int split_x = (cell_width + 1) / 2;
    int split_y = (cell_height + 1) / 2;
    int quadrants = 0;
    switch (scalar) {
    case 0x2580: fill_cell(renderer, x, y, cell_width, block_eighths(4, cell_height), color); return;
    case 0x2588: fill_cell(renderer, x, y, cell_width, cell_height, color); return;
    case 0x2590:
        fill_cell(renderer, x + cell_width - block_eighths(4, cell_width), y,
                  block_eighths(4, cell_width), cell_height, color);
        return;
    case 0x2594: fill_cell(renderer, x, y, cell_width, block_eighths(1, cell_height), color); return;
    case 0x2595:
        fill_cell(renderer, x + cell_width - block_eighths(1, cell_width), y,
                  block_eighths(1, cell_width), cell_height, color);
        return;
    case 0x2596: quadrants = 4; break;   /* lower left */
    case 0x2597: quadrants = 8; break;   /* lower right */
    case 0x2598: quadrants = 1; break;   /* upper left */
    case 0x2599: quadrants = 13; break;  /* upper left, lower left, lower right */
    case 0x259a: quadrants = 9; break;   /* upper left, lower right */
    case 0x259b: quadrants = 7; break;   /* upper left, upper right, lower left */
    case 0x259c: quadrants = 11; break;  /* upper left, upper right, lower right */
    case 0x259d: quadrants = 2; break;   /* upper right */
    case 0x259e: quadrants = 6; break;   /* upper right, lower left */
    case 0x259f: quadrants = 14; break;  /* upper right, lower left, lower right */
    default: {
        int eighths = scalar <= 0x2587u ? (int)(scalar - 0x2580u)
                   : scalar <= 0x258fu ? (int)(0x2590u - scalar)
                   : 0;
        if (scalar <= 0x2587u) {
            int height = block_eighths(eighths, cell_height);
            fill_cell(renderer, x, y + cell_height - height, cell_width, height, color);
        } else {
            fill_cell(renderer, x, y, block_eighths(eighths, cell_width), cell_height, color);
        }
        return;
    }
    }
    if ((quadrants & 1) != 0) fill_cell(renderer, x, y, split_x, split_y, color);
    if ((quadrants & 2) != 0) fill_cell(renderer, x + split_x, y, cell_width - split_x, split_y, color);
    if ((quadrants & 4) != 0) fill_cell(renderer, x, y + split_y, split_x, cell_height - split_y, color);
    if ((quadrants & 8) != 0) fill_cell(renderer, x + split_x, y + split_y, cell_width - split_x, cell_height - split_y, color);
}

static void draw_cell_symbol(TermRenderer *renderer, uint32_t scalar, int x, int y,
                             int cell_width, int cell_height, pixman_color_t color)
{
    if (scalar >= 0x2800u) {
        draw_braille_cell(renderer, scalar, x, y, cell_width, cell_height, color);
    } else if (scalar >= 0x2580u) {
        draw_block_cell(renderer, scalar, x, y, cell_width, cell_height, color);
    } else {
        draw_box_cell(renderer, scalar, x, y, cell_width, cell_height, color);
    }
}

/* Oversized single glyphs (symbols from fallback faces that rasterize at
   their own fullwidth advance) would be erased at the cell boundary by the
   next cell's opaque background fill. When the ink is far larger than the
   cell, box-filter it down to fit, centered, and blend. Small overhangs
   (italic overhang, wide-script pair cells) are left untouched: shrinking
   them would change normal text. */
static bool glyph_needs_fitting(const TermRenderer *renderer,
                                const struct fcft_glyph *glyph, int cell_width,
                                uint32_t scalar)
{
    if (glyph == NULL || glyph->pix == NULL || glyph->is_color_glyph) return false;
    if (pixman_image_get_format(glyph->pix) != PIXMAN_a8) return false;
    /* ASCII faces are designed for the cell: overhang there is stylistic
       (italic tails) and shrinking would change ordinary text. Private use
       is excluded too: powerline separators must touch the cell edges. */
    if (scalar < 0x00a0u) return false;
    if (scalar >= 0xe000u && scalar <= 0xf8ffu) return false;
    int left = glyph->x;
    int right = left + glyph->width;
    int top = renderer->baseline - glyph->y;
    int bottom = top + glyph->height;
    return left < 0 || top < 0 ||
           right > cell_width || bottom > renderer->cell_height;
}

static void composite_glyph_fitted(TermRenderer *renderer, pixman_color_t foreground,
                                   const struct fcft_glyph *glyph, int x, int y,
                                   int cell_width)
{
    const uint8_t *bits = (const uint8_t *)pixman_image_get_data(glyph->pix);
    int stride = pixman_image_get_stride(glyph->pix);
    int source_width = glyph->width;
    int source_height = glyph->height;
    if (source_width <= 0 || source_height <= 0) return;
    int cell_height = renderer->cell_height;
    double scale_x = (double)cell_width / (double)source_width;
    double scale_y = (double)cell_height / (double)source_height;
    double scale = scale_x < scale_y ? scale_x : scale_y;
    int target_width = (int)((double)source_width * scale + 0.5);
    int target_height = (int)((double)source_height * scale + 0.5);
    if (target_width < 1) target_width = 1;
    if (target_height < 1) target_height = 1;
    int dest_x = x + renderer->origin_x + (cell_width - target_width) / 2;
    int dest_y = y + renderer->origin_y + (cell_height - target_height) / 2;
    uint8_t fr = (uint8_t)(foreground.red / 257u);
    uint8_t fg = (uint8_t)(foreground.green / 257u);
    uint8_t fb = (uint8_t)(foreground.blue / 257u);
    for (int ty = 0; ty < target_height; ty++) {
        int py = dest_y + ty;
        if (py < 0 || py >= renderer->height) continue;
        int sy0 = ty * source_height / target_height;
        int sy1 = ((ty + 1) * source_height + target_height - 1) / target_height;
        if (sy1 > source_height) sy1 = source_height;
        for (int tx = 0; tx < target_width; tx++) {
            int px = dest_x + tx;
            if (px < 0 || px >= renderer->width) continue;
            int sx0 = tx * source_width / target_width;
            int sx1 = ((tx + 1) * source_width + target_width - 1) / target_width;
            if (sx1 > source_width) sx1 = source_width;
            unsigned long long total = 0;
            for (int sy = sy0; sy < sy1; sy++) {
                const uint8_t *row = bits + (size_t)sy * (size_t)stride;
                for (int sx = sx0; sx < sx1; sx++) total += row[sx];
            }
            unsigned long long samples =
                (unsigned long long)(sy1 - sy0) * (unsigned long long)(sx1 - sx0);
            if (samples == 0) continue;
            unsigned alpha = (unsigned)((total + samples / 2) / samples);
            if (alpha == 0) continue;
            uint32_t *pixel = renderer_target_pixels(renderer) +
                (size_t)py * renderer_target_stride(renderer) + (size_t)px;
            uint32_t old = *pixel;
            unsigned inverse = 255u - alpha;
            unsigned oa = (old >> 24u) & 0xffu;
            unsigned or_ = (old >> 16u) & 0xffu;
            unsigned og = (old >> 8u) & 0xffu;
            unsigned ob = old & 0xffu;
            unsigned tr = (unsigned)fr * alpha + or_ * inverse + 128u;
            unsigned tg = (unsigned)fg * alpha + og * inverse + 128u;
            unsigned tb = (unsigned)fb * alpha + ob * inverse + 128u;
            unsigned ta = alpha * 255u + oa * inverse + 128u;
            unsigned nr = (tr + (tr >> 8u)) >> 8u;
            unsigned ng = (tg + (tg >> 8u)) >> 8u;
            unsigned nb = (tb + (tb >> 8u)) >> 8u;
            unsigned na = (ta + (ta >> 8u)) >> 8u;
            *pixel = ((uint32_t)na << 24u) | ((uint32_t)nr << 16u) |
                     ((uint32_t)ng << 8u) | (uint32_t)nb;
        }
    }
    damage_add(renderer, dest_x, dest_y, target_width, target_height);
    ink_track(renderer, dest_y, target_height);
}

static void draw_cell_text(TermRenderer *renderer, const TermCellView *view,
                           const TermCell *cell, int x, int y, int cell_pixel_width,
                           pixman_color_t foreground)
{
    uint32_t scalars[16];
    size_t scalar_count = view->grapheme(view->opaque, cell, scalars, 16);
    if (scalar_count == 0) {
        return;
    }
    struct fcft_font *font = font_for_attrs(renderer, cell->attrs);
    if (scalar_count > 1 || scalars[0] >= 128u) trim_glyphs(font);
    if (scalar_count == 1) {
        if (cell_symbol_custom(scalars[0])) {
            draw_cell_symbol(renderer, scalars[0], x, y, cell_pixel_width,
                             renderer->cell_height, foreground);
            return;
        }
        const struct fcft_glyph *glyph = fcft_rasterize_char_utf32(font, scalars[0], FCFT_SUBPIXEL_DEFAULT);
        if (glyph_needs_fitting(renderer, glyph, cell_pixel_width, scalars[0])) {
            composite_glyph_fitted(renderer, foreground, glyph, x, y, cell_pixel_width);
            return;
        }
        composite_glyph(renderer, foreground, glyph, x, y);
        return;
    }

    const struct fcft_grapheme *grapheme = fcft_rasterize_grapheme_utf32(
        font, scalar_count, scalars, FCFT_SUBPIXEL_DEFAULT);
    if (grapheme != NULL && grapheme->count != 0) {
        int pen_x = x;
        for (size_t i = 0; i < grapheme->count; i++) {
            const struct fcft_glyph *glyph = grapheme->glyphs[i];
            composite_glyph(renderer, foreground, glyph, pen_x, y);
            int advance = glyph != NULL ? glyph->advance.x : 0;
            if (advance <= 0 && cell_pixel_width > renderer->cell_width) {
                advance = renderer->cell_width;
            }
            if (pen_x + advance - x > cell_pixel_width) {
                break;
            }
            pen_x += advance;
        }
        return;
    }

    composite_glyph(renderer, foreground,
                    fcft_rasterize_char_utf32(font, scalars[0], FCFT_SUBPIXEL_DEFAULT), x, y);
    for (size_t i = 1; i < scalar_count; i++) {
        if (term_unicode_width(scalars[i]) != 0) {
            continue;
        }
        const struct fcft_glyph *glyph = fcft_rasterize_char_utf32(font, scalars[i], FCFT_SUBPIXEL_DEFAULT);
        int combining_x = x + (glyph != NULL && glyph->x >= 0 ? renderer->cell_width : 0);
        composite_glyph(renderer, foreground, glyph, combining_x, y);
    }
}


static bool shaped_run_candidate(const TermCellView *view, const TermCell *cell)
{
    if (cell == NULL || cell->continuation || cell->width != 1 || cell->scalar < 0x21 ||
        cell_symbol_custom(cell->scalar)) {
        return false;
    }
    uint32_t scalars[2];
    size_t count = view->grapheme(view->opaque, cell, scalars, 2);
    return count == 1 && scalars[0] == cell->scalar;
}

static bool same_shape_style(const TermCell *left, const TermCell *right)
{
    return left->attrs == right->attrs &&
           left->foreground == right->foreground &&
           left->background == right->background &&
           left->hyperlink == right->hyperlink &&
           left->width == right->width;
}

static struct fcft_text_run *acquire_text_run(TermRenderer *renderer, struct fcft_font *font,
                                              const uint32_t *scalars, size_t count, bool *owned)
{
    *owned = false;
    uint64_t key = 1469598103934665603ull;
    for (size_t i = 0; i < count; i++) key = (key ^ scalars[i]) * 1099511628211ull;
    key = (key ^ (uintptr_t)font) * 1099511628211ull;
    key = (key ^ count) * 1099511628211ull;
    unsigned slot = (unsigned)(key % 128u);
    if (renderer->run_cache[slot].key == key &&
        renderer->run_cache[slot].font == font &&
        renderer->run_cache[slot].source_length == count &&
        renderer->run_cache[slot].run != NULL &&
        renderer->run_cache[slot].scalars != NULL &&
        memcmp(renderer->run_cache[slot].scalars, scalars, count * sizeof(uint32_t)) == 0) {
        return renderer->run_cache[slot].run;
    }
    struct fcft_text_run *run = fcft_rasterize_text_run_utf32(font, count, scalars, FCFT_SUBPIXEL_DEFAULT);
    if (run == NULL) return NULL;
    /* cache the run for reuse: identical text shaped every frame (tab
       labels, chrome, repeated terminal rows) was a recurring allocation and
       HarfBuzz shaping pass. cap run size so a few very long rows cannot
       exhaust memory through the cache. */
    size_t pixel_bytes = 0;
    const size_t slot_budget = 32u * 1024u;
    for (size_t i = 0; i < run->count && pixel_bytes <= slot_budget; i++) {
        pixman_image_t *pix = run->glyphs[i]->pix;
        if (pix != NULL)
            pixel_bytes += (size_t)pixman_image_get_stride(pix) * (size_t)pixman_image_get_height(pix);
    }
    if (count <= 512u && pixel_bytes <= slot_budget) {
        uint32_t *scalars_copy = malloc(count * sizeof(uint32_t));
        if (scalars_copy != NULL) {
            memcpy(scalars_copy, scalars, count * sizeof(uint32_t));
            fcft_text_run_destroy(renderer->run_cache[slot].run);
            free(renderer->run_cache[slot].scalars);
            renderer->run_cache[slot].key = key;
            renderer->run_cache[slot].font = font;
            renderer->run_cache[slot].run = run;
            renderer->run_cache[slot].source_length = count;
            renderer->run_cache[slot].scalars = scalars_copy;
            return run;
        }
    }
    *owned = true;
    return run;
}

static void draw_ascii_text_run(TermRenderer *renderer, const TermCellView *view, const TermCell *span,
                                uint16_t row, uint16_t first_column, uint16_t end_column,
                                uint16_t scroll_offset, int y, pixman_color_t foreground)
{
    uint32_t scalars[1024];
    size_t count = 0;
    uint16_t attrs = 0;
    for (uint16_t column = first_column; column < end_column && count < 1024; column++) {
        const TermCell *cell = span != NULL ? &span[column] : view->cell_at(view->opaque, row, column, scroll_offset);
        if (cell == NULL) break;
        if (count == 0) attrs = cell->attrs;
        scalars[count++] = cell->scalar;
    }
    if (count == 0) return;
    struct fcft_font *font = font_for_attrs(renderer, attrs);

    /* Varying log fields rarely repeat. Keep shaping, but reuse individual
       rasters if HarfBuzz confirmed the same glyphs at the same cells. */
    if (fcft_simple_grid_run(font, count, scalars)) {
        for (size_t i = 0; i < count; i++) {
            int x = (int)(first_column + i) * renderer->cell_width;
            const struct fcft_glyph *glyph = fcft_rasterize_char_utf32(font, scalars[i], FCFT_SUBPIXEL_DEFAULT);
            if (glyph_needs_fitting(renderer, glyph, renderer->cell_width, scalars[i])) {
                composite_glyph_fitted(renderer, foreground, glyph, x, y, renderer->cell_width);
            } else {
                composite_glyph(renderer, foreground, glyph, x, y);
            }
        }
        return;
    }

    bool owned = false;
    struct fcft_text_run *run = acquire_text_run(renderer, font, scalars, count, &owned);
    if (run == NULL) {
        for (size_t index = 0; index < count; index++) {
            int x = (int)(first_column + (uint16_t)index) * renderer->cell_width;
            uint16_t col = (uint16_t)(first_column + index);
            const TermCell *cell = span != NULL ? &span[col] : view->cell_at(view->opaque, row, col, scroll_offset);
            if (cell != NULL) draw_cell_text(renderer, view, cell, x, y, renderer->cell_width, foreground);
        }
        return;
    }
    for (size_t index = 0; index < run->count; index++) {
        int cluster = run->cluster[index];
        if (cluster < 0 || (size_t)cluster >= count) continue;
        int x = (int)(first_column + (uint16_t)cluster) * renderer->cell_width;
        /* a ligature glyph legitimately covers several cells: judge its ink
           against the span it replaces, not against one cell */
        size_t next = index + 1 < run->count ? (size_t)run->cluster[index + 1] : count;
        int cells = next > (size_t)cluster ? (int)(next - (size_t)cluster) : 1;
        const struct fcft_glyph *glyph = run->glyphs[index];
        if (glyph_needs_fitting(renderer, glyph, cells * renderer->cell_width, scalars[cluster])) {
            composite_glyph_fitted(renderer, foreground, glyph, x, y, cells * renderer->cell_width);
        } else {
            composite_glyph(renderer, foreground, glyph, x, y);
        }
    }
    if (owned) {
        fcft_text_run_destroy(run);
    }
}

static void blend_rect_impl(TermRenderer *renderer, int x, int y, int width, int height,
                            uint8_t red, uint8_t green, uint8_t blue, unsigned inverse);

void term_renderer_blend_rect(TermRenderer *renderer, int x, int y, int width, int height,
                              uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha)
{
    if (renderer == NULL || width <= 0 || height <= 0 || alpha == 0) {
        return;
    }
    if (x < 0) {
        width += x;
        x = 0;
    }
    if (y < 0) {
        height += y;
        y = 0;
    }
    if (x + width > renderer->width) width = renderer->width - x;
    if (y + height > renderer->height) height = renderer->height - y;
    if (width <= 0 || height <= 0) {
        return;
    }
    damage_add(renderer, x, y, width, height);
    blend_rect_impl(renderer, x, y, width, height, red, green, blue, 255u - alpha);
}

/* alpha-blending for persistent chrome (tab strip, buttons, pane borders):
   identical blending, but does not invalidate the terminal row cache —
   these elements never overlap the terminal grid, so no row content is
   ever disturbed, and they redraw every frame anyway. without this
   separation the strip drawing invalidated the whole grid every frame,
   forcing a full re-render per frame and defeating damage tracking. */
void term_renderer_blend_chrome(TermRenderer *renderer, int x, int y, int width, int height,
                                uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha)
{
    if (renderer == NULL || width <= 0 || height <= 0 || alpha == 0) {
        return;
    }
    if (x < 0) {
        width += x;
        x = 0;
    }
    if (y < 0) {
        height += y;
        y = 0;
    }
    if (x + width > renderer->width) width = renderer->width - x;
    if (y + height > renderer->height) height = renderer->height - y;
    if (width <= 0 || height <= 0) {
        return;
    }
    damage_add(renderer, x, y, width, height);
    blend_rect_impl(renderer, x, y, width, height, red, green, blue, 255u - alpha);
}

/* exact floor(value / 255) for value <= 255 * 255; compiler turns the
   division-free form into shifts instead of a hardware divide per channel */
static inline unsigned div255(unsigned value)
{
    return (value + 1u + (value >> 8u)) >> 8u;
}

/* opaque solid fill through pixman: bulk chrome bands are written by
   libpixman's optimized fill loop instead of per-pixel instrumented C */
static void fill_opaque_rect(TermRenderer *renderer, int x, int y, int width, int height,
                             uint8_t red, uint8_t green, uint8_t blue)
{
    if (x >= INT16_MIN && x <= INT16_MAX && y >= INT16_MIN && y <= INT16_MAX &&
        width <= UINT16_MAX && height <= UINT16_MAX) {
        pixman_color_t color = rgb_color(red, green, blue);
        pixman_rectangle16_t rect = {
            .x = (int16_t)x,
            .y = (int16_t)y,
            .width = (uint16_t)width,
            .height = (uint16_t)height,
        };
        pixman_image_fill_rectangles(PIXMAN_OP_SRC, renderer->image, &color, 1, &rect);
        return;
    }
    uint32_t packed = 0xff000000u | ((uint32_t)red << 16) | ((uint32_t)green << 8) | (uint32_t)blue;
    for (int row = y; row < y + height; row++) {
        uint32_t *pixel = renderer_target_pixels(renderer) + (size_t)row * renderer_target_stride(renderer) + x;
        for (int column = 0; column < width; column++) pixel[column] = packed;
    }
}

static void blend_span_pixels(TermRenderer *renderer, int x, int y, int width,
                              uint8_t red, uint8_t green, uint8_t blue, unsigned alpha)
{
    if (width <= 0) return;
    unsigned inverse = 255u - alpha;
    uint32_t *pixel = renderer_target_pixels(renderer) + (size_t)y * renderer_target_stride(renderer) + (size_t)x;
    for (int column = 0; column < width; column++, pixel++) {
        uint32_t old = *pixel;
        unsigned old_r = (old >> 16) & 0xffu;
        unsigned old_g = (old >> 8) & 0xffu;
        unsigned old_b = old & 0xffu;
        unsigned out_r = div255((unsigned)red * alpha + old_r * inverse);
        unsigned out_g = div255((unsigned)green * alpha + old_g * inverse);
        unsigned out_b = div255((unsigned)blue * alpha + old_b * inverse);
        *pixel = 0xff000000u | ((uint32_t)out_r << 16) | ((uint32_t)out_g << 8) | (uint32_t)out_b;
    }
}

static void blend_rect_impl(TermRenderer *renderer, int x, int y, int width, int height,
                            uint8_t red, uint8_t green, uint8_t blue, unsigned inverse)
{
    if (inverse == 0) {
        fill_opaque_rect(renderer, x, y, width, height, red, green, blue);
        return;
    }
    unsigned alpha = 255u - inverse;
    for (int row = y; row < y + height; row++) {
        blend_span_pixels(renderer, x, row, width, red, green, blue, alpha);
    }
}

void term_renderer_fill_rounded_rect(TermRenderer *renderer, int x, int y, int width, int height,
                                     int radius, uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha)
{
    if (renderer == NULL || width <= 0 || height <= 0 || alpha == 0) return;
    if (radius < 0) radius = 0;
    if (radius * 2 > width) radius = width / 2;
    if (radius * 2 > height) radius = height / 2;
    int x0 = x > 0 ? x : 0;
    int y0 = y > 0 ? y : 0;
    int x1 = x + width < renderer->width ? x + width : renderer->width;
    int y1 = y + height < renderer->height ? y + height : renderer->height;
    if (x0 >= x1 || y0 >= y1) return;
    damage_add(renderer, x0, y0, x1 - x0, y1 - y0);
    bool opaque = alpha == 255;
    uint32_t packed = 0xff000000u | ((uint32_t)red << 16) | ((uint32_t)green << 8) | (uint32_t)blue;
    /* Antialiased corners: pixels near the arc boundary are blended by their
     * coverage, approximated from the signed distance between the pixel
     * center and the ideal circle edge (half-pixel linear ramp). The flat
     * interior and the middle span of corner rows take fast opaque/blend-span
     * paths instead of evaluating sqrt and blending every pixel. */
    int flat_top = y + radius > y0 ? y + radius : y0;
    int flat_bottom = y + height - radius < y1 ? y + height - radius : y1;
    if (flat_top < flat_bottom) {
        if (opaque) {
            fill_opaque_rect(renderer, x0, flat_top, x1 - x0, flat_bottom - flat_top, red, green, blue);
        } else {
            for (int py = flat_top; py < flat_bottom; py++) {
                blend_span_pixels(renderer, x0, py, x1 - x0, red, green, blue, alpha);
            }
        }
    }
    /* two corner bands: top [0, radius) and bottom [height-radius, height) */
    for (int band = 0; band < 2; band++) {
        int row_start = band == 0 ? 0 : height - radius;
        int row_end = band == 0 ? radius : height;
        if (row_start < 0) row_start = 0;
        if (row_end > height) row_end = height;
        for (int row = row_start; row < row_end; row++) {
            int py = y + row;
            if (py < y0 || py >= y1) continue;
            int mid_start = x + radius;
            int mid_end = x + width - radius;
            int span_start = mid_start > x0 ? mid_start : x0;
            int span_end = mid_end < x1 ? mid_end : x1;
            if (span_start < span_end) {
                if (opaque) fill_opaque_rect(renderer, span_start, py, span_end - span_start, 1, red, green, blue);
                else blend_span_pixels(renderer, span_start, py, span_end - span_start, red, green, blue, alpha);
            }
            int corner_y = row < radius ? radius : height - radius;
            int left_start = x0;
            int left_end = x + radius < x1 ? x + radius : x1;
            int right_start = x + width - radius > x0 ? x + width - radius : x0;
            int right_end = x1;
            for (int side = 0; side < 2; side++) {
                int start = side == 0 ? left_start : right_start;
                int end = side == 0 ? left_end : right_end;
                if (start >= end) continue;
                int corner_x = side == 0 ? x + radius : x + width - radius;
                for (int column = start; column < end; column++) {
                    double dx = (double)corner_x - ((double)column + 0.5);
                    double dy = (double)corner_y - ((double)py + 0.5);
                    double dist = sqrt(dx * dx + dy * dy);
                    double edge = (double)radius + 0.5 - dist;
                    if (edge <= 0.0) continue;
                    double coverage = edge >= 1.0 ? 1.0 : edge;
                    unsigned eff_alpha = (unsigned)((double)alpha * coverage + 0.5);
                    if (eff_alpha == 0) continue;
                    uint32_t *pixel = renderer_target_pixels(renderer) + (size_t)py * renderer_target_stride(renderer) + (size_t)column;
                    if (opaque && eff_alpha >= 255u) {
                        *pixel = packed;
                    } else {
                        unsigned inverse = 255u - eff_alpha;
                        uint32_t old = *pixel;
                        unsigned old_r = (old >> 16) & 0xffu;
                        unsigned old_g = (old >> 8) & 0xffu;
                        unsigned old_b = old & 0xffu;
                        unsigned out_r = div255((unsigned)red * eff_alpha + old_r * inverse);
                        unsigned out_g = div255((unsigned)green * eff_alpha + old_g * inverse);
                        unsigned out_b = div255((unsigned)blue * eff_alpha + old_b * inverse);
                        *pixel = 0xff000000u | ((uint32_t)out_r << 16) | ((uint32_t)out_g << 8) | (uint32_t)out_b;
                    }
                }
            }
        }
    }
}

void term_renderer_draw_shadow_box(TermRenderer *renderer, int x, int y, int width, int height, int radius)
{
    if (renderer == NULL) return;
    /* Layered soft shadow approximation: expanding rounded rects with decreasing alpha. */
    for (int layer = 4; layer >= 1; layer--) {
        int expand = layer * 3;
        uint8_t alpha = (uint8_t)(10 + (5 - layer) * 4);
        term_renderer_fill_rounded_rect(renderer, x - expand / 2, y - expand / 2 + 3,
                                        width + expand, height + expand,
                                        radius + expand / 2, 0, 0, 0, alpha);
    }
}

void term_renderer_draw_text(TermRenderer *renderer, int x, int y, const char *text,
                             uint8_t red, uint8_t green, uint8_t blue)
{
    if (renderer == NULL || text == NULL || text[0] == '\0') return;
    uint32_t scalars[256];
    size_t count = 0;
    TermUtf8Decoder decoder;
    term_utf8_reset(&decoder);
    for (const uint8_t *byte = (const uint8_t *)text; *byte != 0 && count < 256; byte++) {
        uint32_t scalar = 0;
        TermUtf8Result result = term_utf8_feed(&decoder, *byte, &scalar);
        if (result == TERM_UTF8_SCALAR || result == TERM_UTF8_INVALID) {
            scalars[count++] = scalar;
        }
    }
    if (count == 0) return;
    pixman_color_t foreground = rgb_color(red, green, blue);
    int pen_x = x;
    bool owned = false;
    struct fcft_text_run *run = acquire_text_run(renderer, renderer->font, scalars, count, &owned);
    if (run != NULL) {
        for (size_t i = 0; i < run->count; i++) {
            const struct fcft_glyph *glyph = run->glyphs[i];
            composite_glyph(renderer, foreground, glyph, pen_x, y);
            if (glyph != NULL) pen_x += glyph->advance.x > 0 ? glyph->advance.x : renderer->cell_width;
        }
        if (owned) fcft_text_run_destroy(run);
    } else {
        trim_glyphs(renderer->font);
        for (size_t i = 0; i < count; i++) {
            const struct fcft_glyph *glyph = fcft_rasterize_char_utf32(renderer->font, scalars[i], FCFT_SUBPIXEL_DEFAULT);
            composite_glyph(renderer, foreground, glyph, pen_x, y);
            pen_x += glyph != NULL && glyph->advance.x > 0 ? glyph->advance.x : renderer->cell_width;
        }
    }
}

void term_renderer_draw_preedit(TermRenderer *renderer, int x, int y, const char *text)
{
    if (renderer == NULL || text == NULL || text[0] == '\0') {
        return;
    }
    uint32_t scalars[256];
    size_t count = 0;
    TermUtf8Decoder decoder;
    term_utf8_reset(&decoder);
    for (const uint8_t *byte = (const uint8_t *)text; *byte != 0 && count < 256; byte++) {
        uint32_t scalar = 0;
        TermUtf8Result result = term_utf8_feed(&decoder, *byte, &scalar);
        if (result == TERM_UTF8_SCALAR || result == TERM_UTF8_INVALID) {
            scalars[count++] = scalar;
        }
    }
    if (count == 0) {
        return;
    }

    bool owned = false;
    struct fcft_text_run *run = acquire_text_run(renderer, renderer->font, scalars, count, &owned);
    pixman_color_t foreground = rgb_color(0xff, 0xff, 0xff);
    pixman_color_t background = rgb_color(0x30, 0x40, 0x68);
    int advance_total = 0;
    if (run != NULL) {
        for (size_t i = 0; i < run->count; i++) {
            if (run->glyphs[i] != NULL) advance_total += run->glyphs[i]->advance.x;
        }
    }
    if (advance_total <= 0) advance_total = (int)count * renderer->cell_width;
    fill_cell(renderer, x, y, advance_total + 2, renderer->cell_height, background);

    int pen_x = x + 1;
    if (run != NULL) {
        for (size_t i = 0; i < run->count; i++) {
            const struct fcft_glyph *glyph = run->glyphs[i];
            composite_glyph(renderer, foreground, glyph, pen_x, y);
            if (glyph != NULL) pen_x += glyph->advance.x > 0 ? glyph->advance.x : renderer->cell_width;
        }
        if (owned) fcft_text_run_destroy(run);
    } else {
        trim_glyphs(renderer->font);
        for (size_t i = 0; i < count; i++) {
            const struct fcft_glyph *glyph = fcft_rasterize_char_utf32(renderer->font, scalars[i], FCFT_SUBPIXEL_DEFAULT);
            composite_glyph(renderer, foreground, glyph, pen_x, y);
            pen_x += glyph != NULL && glyph->advance.x > 0 ? glyph->advance.x : renderer->cell_width;
        }
    }
    fill_cell(renderer, x, y + renderer->cell_height - 2, advance_total + 2, 1, foreground);
}


static bool same_cell(const TermCell *left, const TermCell *right)
{
    return left->scalar == right->scalar &&
           left->width == right->width &&
           left->continuation == right->continuation &&
           left->attrs == right->attrs &&
           left->hyperlink == right->hyperlink &&
           left->foreground == right->foreground &&
           left->background == right->background;
}

static const TermCell *live_span(const TermCellView *view, uint16_t row, uint16_t scroll_offset)
{
    if (scroll_offset != 0 || view->row_cells == NULL) return NULL;
    uint16_t width = 0;
    const TermCell *cells = view->row_cells(view->opaque, row, &width);
    return width == view->columns ? cells : NULL;
}

/* Each atlas entry is a complete row key followed by packed scanlines.
   Probe the successor of the last hit first: a scroll usually traverses
   the FIFO in insertion order. Never assume a matching hash means equal
   pixels or copy from the (potentially discarded) old window surface. */
static bool row_tile(TermRenderer *r, const TermCell *span, int y, bool store, bool repaint_below)
{
    if (span == NULL || r->tile_columns == 0) return false;
    size_t keys = (size_t)r->tile_columns * sizeof(*span);
    size_t pitch = (size_t)r->tile_columns * (size_t)r->cell_width * sizeof(uint32_t);
    size_t bytes = keys + pitch * (size_t)r->cell_height;
    if (bytes > TILE_BUDGET) return false;
    unsigned capacity = (unsigned)(TILE_BUDGET / bytes);
    if (capacity > 64u) capacity = 64u;
    uint8_t *tile = NULL;
    if (store) {
        if (r->tiles == NULL) r->tiles = malloc(TILE_BUDGET);
        if (r->tiles == NULL) return false;
        tile = r->tiles + r->tile_next * bytes;
        memcpy(tile, span, keys);
        r->tile_spill[r->tile_next] = r->spills_down;
        if (r->tile_count < capacity) r->tile_count++;
        r->tile_next = (r->tile_next + 1u) % capacity;
    } else {
        unsigned slot = r->tile_hint;
        for (unsigned n = 0; n < r->tile_count; n++) {
            uint8_t *candidate = r->tiles + slot * bytes;
            /* Descenders can extend one pixel into the next row. A
               top-to-bottom repaint overwrites that ink with opaque
               backgrounds, but without such a repaint we must draw it. */
            bool usable = repaint_below || !r->tile_spill[slot];
            if (++slot == r->tile_count) slot = 0;
            if (usable && memcmp(candidate, span, keys) == 0) {
                tile = candidate;
                r->tile_hint = slot;
                break;
            }
        }
        if (tile == NULL) return false;
    }
    size_t stride = renderer_target_stride(r);
    uint32_t *target = renderer_target_pixels(r) + (size_t)(r->origin_y + y) * stride + (size_t)r->origin_x;
    size_t lines = (size_t)r->cell_height;
    if (pitch == stride * sizeof(uint32_t)) {
        pitch *= lines;
        lines = 1;
    }
    for (size_t i = 0; i < lines; i++) {
        uint8_t *pixels = tile + keys + i * pitch;
        if (store) memcpy(pixels, target + i * stride, pitch);
        else memcpy(target + i * stride, pixels, pitch);
    }
    return true;
}

static bool row_is_unchanged(TermRenderer *renderer, const TermCellView *view,
                             uint16_t row, uint16_t scroll_offset, uint16_t cursor_state, uint16_t columns)
{
    if (!renderer->cache_valid) {
        return false;
    }
    size_t cache_index = (size_t)row * renderer->columns;
    TermCell *cached = &renderer->cell_cache[cache_index];
    if (renderer->cursor_cache[row] != cursor_state) {
        return false;
    }
    const TermCell *span = live_span(view, row, scroll_offset);
    if (span != NULL) return memcmp(cached, span, columns * sizeof(*span)) == 0;
    for (uint16_t column = 0; column < columns; column++) {
        const TermCell *cell = view->cell_at(view->opaque, row, column, scroll_offset);
        if (cell == NULL || !same_cell(cell, &cached[column])) {
            return false;
        }
    }
    return true;
}

static void cache_row(TermRenderer *renderer, const TermCellView *view, const TermCell *span,
                      uint16_t row, uint16_t scroll_offset, uint16_t cursor_state, uint16_t columns)
{
    size_t cache_index = (size_t)row * renderer->columns;
    renderer->cursor_cache[row] = cursor_state;
    if (span != NULL) {
        memcpy(renderer->cell_cache + cache_index, span, columns * sizeof(*span));
        return;
    }
    for (uint16_t column = 0; column < columns; column++) {
        const TermCell *cell = view->cell_at(view->opaque, row, column, scroll_offset);
        if (cell != NULL) {
            renderer->cell_cache[cache_index + column] = *cell;
        }
    }
}

static TermCellPoint view_cursor(const TermCellView *view)
{
    TermCellPoint point = {.row = view->cursor_row, .column = view->cursor_column};
    return point;
}

bool term_renderer_draw_view(TermRenderer *renderer, const TermCellView *view, uint16_t scroll_offset, int origin_x, int origin_y)
{
    if (renderer == NULL || view == NULL ||
        view->columns > renderer->columns || view->rows > renderer->rows ||
        renderer->rows > 1024 ||
        origin_x < 0 || origin_y < 0 ||
        origin_x + (int)view->columns * renderer->cell_width > renderer->width ||
        origin_y + (int)view->rows * renderer->cell_height > renderer->height) {
        return false;
    }
    uint16_t terminal_columns = view->columns;
    uint16_t terminal_rows = view->rows;
    renderer->origin_x = origin_x;
    renderer->origin_y = origin_y;
    pixman_region32_t clip;
    pixman_region32_init_rect(&clip, origin_x, origin_y,
                              (unsigned)terminal_columns * (unsigned)renderer->cell_width,
                              (unsigned)terminal_rows * (unsigned)renderer->cell_height);
    (void)pixman_image_set_clip_region32(renderer->image, &clip);
    pixman_region32_fini(&clip);

    bool reverse = (((TermMode)view->modes) & TERM_MODE_REVERSE_VIDEO) != 0;
    if (renderer->tile_columns != terminal_columns || renderer->reverse_video != reverse) {
        renderer->tile_columns = terminal_columns;
        renderer->tile_count = renderer->tile_hint = renderer->tile_next = 0;
    }
    renderer->reverse_video = reverse;
    const uint8_t *default_fg_rgb = renderer->reverse_video ? renderer->default_background_rgb : renderer->default_foreground_rgb;
    const uint8_t *default_bg_rgb = renderer->reverse_video ? renderer->default_foreground_rgb : renderer->default_background_rgb;
    pixman_color_t default_foreground = rgb_color(default_fg_rgb[0], default_fg_rgb[1], default_fg_rgb[2]);
    pixman_color_t default_background = rgb_color(default_bg_rgb[0], default_bg_rgb[1], default_bg_rgb[2]);
    bool reverse_video = renderer->reverse_video;
    TermCellPoint cursor = view_cursor(view);
    bool cursor_visible = scroll_offset == 0 && (((TermMode)view->modes) & TERM_MODE_CURSOR_VISIBLE) != 0;
    bool cursor_blink = view->cursor_blink;
    TermCursorStyle cursor_style = ((TermCursorStyle)view->cursor_style);

    if (renderer->overlay_dirty || !renderer->cache_valid ||
        renderer->cache_scroll_offset != scroll_offset ||
        renderer->cache_cursor_style != (uint8_t)cursor_style ||
        renderer->cache_cursor_visible != cursor_visible ||
        renderer->cache_cursor_blink != cursor_blink ||
        renderer->cache_reverse_video != reverse_video ||
        renderer->cache_terminal != view->opaque ||
        renderer->cache_columns != terminal_columns ||
        renderer->cache_rows != terminal_rows ||
        renderer->cache_origin_x != origin_x ||
        renderer->cache_origin_y != origin_y) {
        renderer->cache_valid = false;
        renderer->overlay_dirty = false;
    }

    bool changed_rows[1024] = {false};
    uint16_t cursor_states[1024];
    for (uint16_t row = 0; row < terminal_rows; row++) {
        cursor_states[row] = cursor_visible && cursor.row == row ? (uint16_t)(cursor.column + 1u) : 0u;
        changed_rows[row] = !row_is_unchanged(renderer, view, row, scroll_offset, cursor_states[row], terminal_columns);
    }

    /* blink-toggle precision: a row's rendered output depends on the blink
       phase only when it contains TERM_ATTR_BLINK cells or the cursor. */
    if (renderer->cache_valid && renderer->blink_visible != renderer->cache_blink_visible) {
        for (uint16_t row = 0; row < terminal_rows; row++) {
            if (renderer->row_blink[row]) changed_rows[row] = true;
        }
        if (cursor_blink && scroll_offset == 0 && cursor.row < terminal_rows) {
            changed_rows[cursor.row] = true;
        }
    }

    /* fixpoint expansion: glyph ink may extend beyond its owning row. ink
       landing inside the redraw set is exactly correct (see ink_track), but
       ink crossing into a row outside the set would blend over memory that
       the reclaimer may have zeroed. detect crossings after each pass using
       the actual post-clip ink extents, pull the affected rows into the set,
       and repeat. repetition is exact because every redrawn row restarts
       from OP_SRC fills, erasing all residue from earlier passes before
       blending again. termination is guaranteed: the row set grows
       monotonically and is bounded by the viewport. in the common case —
       fonts whose ink stays within line height — one pass suffices. */
    bool redraw_rows[1024] = {false};
    bool expansion_needed;
    renderer->defer_cell_damage = true;
    do {
        memset(renderer->ink_rows, 0, terminal_rows * sizeof(bool));
        expansion_needed = false;
        for (uint16_t row = 0; row < terminal_rows; row++) {
            redraw_rows[row] = redraw_rows[row] ||
                               changed_rows[row] ||
                               (row != 0 && changed_rows[row - 1]) ||
                               (row + 1 < terminal_rows && changed_rows[row + 1]);
        }

    for (uint16_t row = 0; row < terminal_rows; row++) {
        bool redraw = redraw_rows[row];
        if (!redraw) {
            continue;
        }
        uint16_t cursor_state = cursor_states[row];
        const TermCell *span = live_span(view, row, scroll_offset);
        int y = (int)row * renderer->cell_height;
        renderer->row_blink[row] = false;
        bool repaint_below = row + 1 < terminal_rows && redraw_rows[row + 1];
        if (row_tile(renderer, span, y, false, repaint_below)) {
            cache_row(renderer, view, span, row, scroll_offset, cursor_state, terminal_columns);
            continue;
        }
        renderer->tile_y = y;
        renderer->tile_eligible = span != NULL;
        renderer->spills_down = false;
        /* Only cache self-contained cells. No pooled grapheme ids, dynamic
           decorations or blinking. A wide pair must fully cover both cells.
           Ink extents are checked in composite_glyph before clipping. */
        for (uint16_t i = 0; renderer->tile_eligible && i < terminal_columns; i++) {
            const TermCell *c = &span[i];
            if (c->scalar > 0x10ffffu || c->continuation || c->hyperlink != 0 ||
                (c->attrs & ~(TERM_ATTR_BOLD | TERM_ATTR_FAINT | TERM_ATTR_ITALIC |
                              TERM_ATTR_INVERSE | TERM_ATTR_CONCEAL)) != 0)
                renderer->tile_eligible = false;
            if (c->width == 2 && i + 1 < terminal_columns && span[i + 1].continuation) i++;
            else if (c->width != 1) renderer->tile_eligible = false;
        }
        for (uint16_t column = 0; column < terminal_columns; column++) {
            int x = (int)column * renderer->cell_width;
            const TermCell *cell = span != NULL ? &span[column] : view->cell_at(view->opaque, row, column, scroll_offset);
            if (cell == NULL) {
                fill_cell(renderer, x, y, renderer->cell_width, renderer->cell_height, default_background);
                continue;
            }
            if (cell->continuation) {
                /* the width-2 cell at the previous column already painted
                 * background and glyph across both cells; drawing anything
                 * here would overwrite the right half of the wide glyph */
                continue;
            }
            if ((cell->attrs & TERM_ATTR_BLINK) != 0) renderer->row_blink[row] = true;
            int cell_pixel_width = renderer->cell_width * (cell->width == 2 ? 2 : 1);

            /* Erased suffixes and indentation need just one solid fill. */
            if (span != NULL && cell->scalar == ' ' && cell->width == 1 &&
                cell->attrs == 0 && cell->hyperlink == 0) {
                uint16_t end = (uint16_t)(column + 1u);
                while (end < terminal_columns && span[end].scalar == ' ' &&
                       span[end].width == 1 && !span[end].continuation &&
                       span[end].attrs == 0 && span[end].hyperlink == 0 &&
                       span[end].background == cell->background) end++;
                fill_cell(renderer, x, y, (end - column) * renderer->cell_width, renderer->cell_height,
                          resolve_color(renderer, term_color_unpack(cell->background), false));
                column = (uint16_t)(end - 1u);
                continue;
            }

            if (renderer->ligatures && shaped_run_candidate(view, cell) &&
                (cell->attrs & TERM_ATTR_CONCEAL) == 0 &&
                ((cell->attrs & TERM_ATTR_BLINK) == 0 || renderer->blink_visible)) {
                uint16_t end_column = (uint16_t)(column + 1u);
                while (end_column < terminal_columns && end_column - column < 1024) {
                    const TermCell *next = span != NULL ? &span[end_column] : view->cell_at(view->opaque, row, end_column, scroll_offset);
                    if (!shaped_run_candidate(view, next) || !same_shape_style(cell, next)) break;
                    end_column++;
                }
                if ((unsigned)(end_column - column) >= 2u) {
                    /* same_shape_style includes both colors and all attrs. */
                    pixman_color_t run_foreground = resolve_color(renderer, term_color_unpack(cell->foreground), true);
                    pixman_color_t run_background = resolve_color(renderer, term_color_unpack(cell->background), false);
                    if ((cell->attrs & TERM_ATTR_INVERSE) != 0) {
                        pixman_color_t tmp = run_background;
                        run_background = run_foreground;
                        run_foreground = tmp;
                    }
                    fill_cell(renderer, x, y, (end_column - column) * renderer->cell_width,
                              renderer->cell_height, run_background);
                    if ((cell->attrs & TERM_ATTR_FAINT) != 0) run_foreground = dim_color(run_foreground);
                    draw_ascii_text_run(renderer, view, span, row, column, end_column, scroll_offset, y, run_foreground);
                    if (cell->hyperlink == 0 && (cell->attrs & (TERM_ATTR_UNDERLINE | TERM_ATTR_UNDERLINE_DOUBLE |
                            TERM_ATTR_UNDERLINE_CURLY | TERM_ATTR_UNDERLINE_DOTTED | TERM_ATTR_UNDERLINE_DASHED |
                            TERM_ATTR_STRIKE | TERM_ATTR_OVERLINE)) == 0) {
                        column = (uint16_t)(end_column - 1u);
                        continue;
                    }
                    for (uint16_t part = column; part < end_column; part++) {
                        const TermCell *part_cell = cell;
                        int part_x = (int)part * renderer->cell_width;
                        pixman_color_t part_foreground = run_foreground;
                        if (part_cell->hyperlink != 0 ||
                            (part_cell->attrs & (TERM_ATTR_UNDERLINE | TERM_ATTR_UNDERLINE_DOUBLE |
                                                TERM_ATTR_UNDERLINE_CURLY | TERM_ATTR_UNDERLINE_DOTTED |
                                                TERM_ATTR_UNDERLINE_DASHED)) != 0) {
                            draw_underline(renderer, part_cell, part_x, y, renderer->cell_width, part_foreground);
                        }
                        if ((part_cell->attrs & TERM_ATTR_STRIKE) != 0) {
                            int strike_y = y + renderer->baseline + renderer->font->strikeout.position;
                            int thickness = renderer->font->strikeout.thickness > 0 ? renderer->font->strikeout.thickness : 1;
                            fill_cell(renderer, part_x, strike_y, renderer->cell_width, thickness, part_foreground);
                        }
                        if ((part_cell->attrs & TERM_ATTR_OVERLINE) != 0) {
                            fill_cell(renderer, part_x, y, renderer->cell_width, 1, part_foreground);
                        }
                    }
                    column = (uint16_t)(end_column - 1u);
                    continue;
                }
            }

            pixman_color_t foreground = resolve_color(renderer, term_color_unpack(cell->foreground), true);
            pixman_color_t background = resolve_color(renderer, term_color_unpack(cell->background), false);
            if ((cell->attrs & TERM_ATTR_INVERSE) != 0) {
                pixman_color_t temporary = foreground;
                foreground = background;
                background = temporary;
            }
            if ((cell->attrs & TERM_ATTR_FAINT) != 0) {
                foreground = dim_color(foreground);
            }
            foreground = apply_minimum_contrast(foreground, background, renderer->minimum_contrast_x10);
            fill_cell(renderer, x, y, cell_pixel_width, renderer->cell_height, background);

            if (!cell->continuation && cell->scalar >= 0x20 && cell->scalar != 0x7f &&
                (cell->attrs & TERM_ATTR_CONCEAL) == 0 &&
                ((cell->attrs & TERM_ATTR_BLINK) == 0 || renderer->blink_visible) && cell->scalar != ' ') {
                draw_cell_text(renderer, view, cell, x, y, cell_pixel_width, foreground);
            }

            if (cell->hyperlink != 0 ||
                (cell->attrs & (TERM_ATTR_UNDERLINE | TERM_ATTR_UNDERLINE_DOUBLE |
                                TERM_ATTR_UNDERLINE_CURLY | TERM_ATTR_UNDERLINE_DOTTED |
                                TERM_ATTR_UNDERLINE_DASHED)) != 0) {
                draw_underline(renderer, cell, x, y, cell_pixel_width, foreground);
            }
            if ((cell->attrs & TERM_ATTR_STRIKE) != 0) {
                int strike_y = y + renderer->baseline + renderer->font->strikeout.position;
                int thickness = renderer->font->strikeout.thickness > 0 ? renderer->font->strikeout.thickness : 1;
                fill_cell(renderer, x, strike_y, cell_pixel_width, thickness, foreground);
            }
            if ((cell->attrs & TERM_ATTR_OVERLINE) != 0) {
                fill_cell(renderer, x, y, cell_pixel_width, 1, foreground);
            }
        }
        if (renderer->tile_eligible && (!renderer->spills_down || repaint_below))
            (void)row_tile(renderer, span, y, true, repaint_below);
        renderer->tile_eligible = false;
        cache_row(renderer, view, span, row, scroll_offset, cursor_state, terminal_columns);
    }

        /* expansion check: rows that received ink but are outside the redraw
           set must join it and the pass repeats (see the design note above).
           rows beyond the viewport do not exist, so clip there. */
        for (uint16_t row = 0; row < terminal_rows; row++) {
            if (renderer->ink_rows[row] && !redraw_rows[row]) {
                redraw_rows[row] = true;
                expansion_needed = true;
            }
        }
    } while (expansion_needed);
    renderer->defer_cell_damage = false;
    memcpy(renderer->last_redraw_rows, redraw_rows, sizeof(redraw_rows));
    /* one damage rectangle per redrawn text row: the grid redraw pass is
       contiguous horizontal bands, so this collapses thousands of per-cell
       and per-glyph unions into a handful of rectangles and lets the damage
       region stay small enough for exact-rect presentation */
    unsigned row_pixels = (unsigned)terminal_columns * (unsigned)renderer->cell_width;
    uint16_t run_start = 0;
    bool in_run = false;
    for (uint16_t row = 0; row <= terminal_rows; row++) {
        bool redraw = row < terminal_rows && redraw_rows[row];
        if (redraw && !in_run) {
            run_start = row;
            in_run = true;
        } else if (!redraw && in_run) {
            damage_add(renderer, origin_x,
                       origin_y + (int)run_start * renderer->cell_height,
                       (int)row_pixels, (int)(row - run_start) * renderer->cell_height);
            in_run = false;
        }
    }
    renderer->cache_valid = true;
    renderer->cache_scroll_offset = scroll_offset;
    renderer->cache_cursor_style = (uint8_t)cursor_style;
    renderer->cache_cursor_visible = cursor_visible;
    renderer->cache_cursor_blink = cursor_blink;
    renderer->cache_reverse_video = reverse_video;
    renderer->cache_terminal = view->opaque;
    renderer->cache_columns = terminal_columns;
    renderer->cache_rows = terminal_rows;
    renderer->cache_origin_x = origin_x;
    renderer->cache_origin_y = origin_y;
    renderer->cache_blink_visible = renderer->blink_visible;
    renderer->blink_cells_present = memchr(renderer->row_blink, 1, terminal_rows) != NULL;

    int cursor_x = (int)cursor.column * renderer->cell_width;
    int cursor_y = (int)cursor.row * renderer->cell_height;
    if (scroll_offset == 0 && (((TermMode)view->modes) & TERM_MODE_CURSOR_VISIBLE) != 0 &&
        (!cursor_blink || renderer->blink_visible)) {
        pixman_color_t cursor_color = rgb_color(renderer->cursor_rgb[0], renderer->cursor_rgb[1], renderer->cursor_rgb[2]);
        TermCursorStyle style = ((TermCursorStyle)view->cursor_style);
        if (style == TERM_CURSOR_UNDERLINE) {
            fill_cell(renderer, cursor_x, cursor_y + renderer->cell_height - 2, renderer->cell_width, 2, cursor_color);
        } else if (style == TERM_CURSOR_BAR) {
            fill_cell(renderer, cursor_x, cursor_y, 2, renderer->cell_height, cursor_color);
        } else {
            fill_cell(renderer, cursor_x, cursor_y, renderer->cell_width, 1, cursor_color);
            fill_cell(renderer, cursor_x, cursor_y + renderer->cell_height - 1, renderer->cell_width, 1, cursor_color);
            fill_cell(renderer, cursor_x, cursor_y, 1, renderer->cell_height, cursor_color);
            fill_cell(renderer, cursor_x + renderer->cell_width - 1, cursor_y, 1, renderer->cell_height, cursor_color);
        }
    }

    (void)default_foreground;
    (void)default_background;
    (void)pixman_image_set_clip_region32(renderer->image, NULL);
    renderer->origin_x = 0;
    renderer->origin_y = 0;
    return true;
}

/* termcore-backed provider: the live terminal itself supplies the view.
   grapheme access needs the terminal object, which is what opaque carries */
static const TermCell *termcore_view_cell_at(const void *opaque, uint16_t row, uint16_t column, uint16_t scroll_offset)
{
    return term_view_cell_at((const TermTerminal *)opaque, row, column, scroll_offset);
}

static const TermCell *termcore_view_row(const void *opaque, uint16_t row, uint16_t *width)
{
    return term_row_cells(opaque, row, width);
}

static size_t termcore_view_grapheme(const void *opaque, const TermCell *cell, uint32_t *scalars_out, size_t capacity)
{
    return term_cell_grapheme((const TermTerminal *)opaque, cell, scalars_out, capacity);
}

TermCellView term_view_from_terminal(const TermTerminal *terminal)
{
    TermCellPoint cursor = term_cursor(terminal);
    TermCursorStyle cursor_style_value = term_cursor_style(terminal);
    TermCellView view = {
        .opaque = terminal,
        .cell_at = termcore_view_cell_at,
        .row_cells = termcore_view_row,
        .grapheme = termcore_view_grapheme,
        .columns = term_columns(terminal),
        .rows = term_rows(terminal),
        .modes = (uint64_t)term_modes(terminal),
        .cursor_row = cursor.row,
        .cursor_column = cursor.column,
        .cursor_style = (uint8_t)cursor_style_value,
        .cursor_blink = term_cursor_blink(terminal),
    };
    return view;
}

bool term_renderer_draw_scrolled_viewport(TermRenderer *renderer, const TermTerminal *terminal, uint16_t scroll_offset, int origin_x, int origin_y)
{
    if (terminal == NULL) return false;
    TermCellView view = term_view_from_terminal(terminal);
    return term_renderer_draw_view(renderer, &view, scroll_offset, origin_x, origin_y);
}

bool term_renderer_draw_scrolled(TermRenderer *renderer, const TermTerminal *terminal, uint16_t scroll_offset)
{
    return term_renderer_draw_scrolled_viewport(renderer, terminal, scroll_offset, 0, 0);
}

bool term_renderer_draw(TermRenderer *renderer, const TermTerminal *terminal)
{
    return term_renderer_draw_scrolled(renderer, terminal, 0);
}

uint32_t *term_renderer_pixels(TermRenderer *renderer)
{
    return renderer->external_pixels != NULL ? renderer->external_pixels : renderer->pixels;
}

size_t term_renderer_pitch(const TermRenderer *renderer)
{
    return renderer->external_pixels != NULL
        ? renderer->external_stride
        : (size_t)renderer->width * sizeof(uint32_t);
}

int term_renderer_pixel_width(const TermRenderer *renderer)
{
    return renderer->width;
}

int term_renderer_pixel_height(const TermRenderer *renderer)
{
    return renderer->height;
}

int term_renderer_cell_width(const TermRenderer *renderer)
{
    return renderer->cell_width;
}

int term_renderer_cell_height(const TermRenderer *renderer)
{
    return renderer->cell_height;
}

void term_renderer_draw_image(TermRenderer *renderer, const uint8_t *rgba, int width, int height,
                              int dest_x, int dest_y, int dest_width, int dest_height)
{
    if (renderer == NULL || rgba == NULL || width <= 0 || height <= 0 ||
        dest_width <= 0 || dest_height <= 0) {
        return;
    }
    pixman_image_t *source = pixman_image_create_bits(
        PIXMAN_a8r8g8b8, width, height, (uint32_t *)(uintptr_t)rgba, width * 4);
    if (source == NULL) {
        return;
    }
    struct pixman_transform transform;
    pixman_transform_init_identity(&transform);
    double scale_x = (double)width / (double)dest_width;
    double scale_y = (double)height / (double)dest_height;
    (void)pixman_transform_scale(&transform, NULL,
                                 pixman_double_to_fixed(scale_x),
                                 pixman_double_to_fixed(scale_y));
    (void)pixman_image_set_transform(source, &transform);
    pixman_image_set_repeat(source, PIXMAN_REPEAT_NONE);
    pixman_image_composite32(
        PIXMAN_OP_OVER,
        source,
        NULL,
        renderer->image,
        0, 0,
        0, 0,
        dest_x + renderer->origin_x,
        dest_y + renderer->origin_y,
        (uint16_t)dest_width,
        (uint16_t)dest_height);
    damage_add(renderer, dest_x + renderer->origin_x, dest_y + renderer->origin_y, dest_width, dest_height);
    /* The row cache describes the underlying text, not these pixels. */
    renderer->overlay_dirty = true;
    pixman_image_unref(source);
}
