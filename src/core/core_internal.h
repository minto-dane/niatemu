#ifndef NIATEMU_CORE_INTERNAL_H
#define NIATEMU_CORE_INTERNAL_H

#include "core/term.h"
#include "core/unicode.h"

#include <utf8proc.h>

#include <stdlib.h>
#include <string.h>

#define TERM_MAX_PARAMS 16u
#define TERM_MAX_SUBPARAMS 4u
/* escape-sequence payload cap. kitty graphics chunks are conventionally
 * up to 4096 bytes of base64 per APC sequence (kitty icat uses exactly
 * 4096), so a smaller cap silently corrupts real-world image transfers;
 * 8192 leaves headroom for keys and larger senders. this buffer is inline
 * in the terminal object — the cost is a fixed 8 KiB per terminal. */
#define TERM_STRING_CAPACITY 8192u
#define TERM_TITLE_CAPACITY 256u
#define TERM_OUTPUT_CAPACITY 4096u
#define TERM_COMPOSED_BASE 0x110000u
#define TERM_COMPOSED_POOL_SIZE 4096u
#define TERM_COMPOSED_HASH_SIZE 4096u
#define TERM_HYPERLINK_POOL_SIZE 1024u
#define TERM_HYPERLINK_CAPACITY 256u
#define TERM_OSC52_CAPACITY 2048u
#define TERM_TITLE_STACK_SIZE 10u
#define TERM_COMPOSED_MAX_SCALARS 16u
#define TERM_KITTY_KEYBOARD_STACK_SIZE 8u

typedef enum TermParserState {
    TERM_PARSER_GROUND = 0,
    TERM_PARSER_ESCAPE,
    TERM_PARSER_ESCAPE_INTERMEDIATE,
    TERM_PARSER_CSI,
    TERM_PARSER_STRING_OSC,
    TERM_PARSER_STRING_DCS,
    TERM_PARSER_STRING_SOS,
    TERM_PARSER_STRING_PM,
    TERM_PARSER_STRING_APC,
    TERM_PARSER_STRING_ESC,
} TermParserState;

typedef struct TermCsiParam {
    uint16_t value;
    bool present;
    uint16_t sub[TERM_MAX_SUBPARAMS];
    bool sub_present[TERM_MAX_SUBPARAMS];
    uint8_t sub_count;
} TermCsiParam;

typedef struct TermGraphemeEntry {
    uint32_t scalars[TERM_COMPOSED_MAX_SCALARS];
    uint32_t references;
    uint8_t length;
    uint8_t width;
    uint16_t hash_next;
} TermGraphemeEntry;

typedef struct TermHyperlinkEntry {
    char uri[TERM_HYPERLINK_CAPACITY];
    uint32_t references;
    uint8_t length;
} TermHyperlinkEntry;

typedef struct TermParser {
    TermParserState state;
    TermParserState string_state;
    TermUtf8Decoder utf8;
    utf8proc_int32_t grapheme_state;
    uint32_t grapheme_last;
    bool grapheme_have_last;
    uint16_t last_glyph_row;
    uint16_t last_glyph_column;
    bool last_glyph_valid;
    uint32_t repeat_scalars[TERM_COMPOSED_MAX_SCALARS];
    uint8_t repeat_length;
    TermCsiParam params[TERM_MAX_PARAMS];
    uint8_t param_count;
    uint8_t private_marker;
    uint8_t intermediate[4];
    uint8_t intermediate_count;
    bool malformed;
    uint8_t string[TERM_STRING_CAPACITY];
    uint16_t string_length;
    bool string_truncated;
    bool string_bel_terminated;
} TermParser;

#define TERM_COMMAND_INPUT_VALID 1u
#define TERM_COMMAND_OUTPUT_VALID 2u
#define TERM_COMMAND_FINISH_VALID 4u

typedef struct TermCommandRecord {
    uint32_t prompt_row;
    uint32_t input_row;
    uint32_t output_row;
    uint32_t finish_row;
    int32_t exit_status;
    uint8_t valid_mask;
} TermCommandRecord;

typedef struct TermSavedCursor {
    bool valid;
    TermCellPoint cursor;
    bool wrap_pending;
    bool origin_mode;
    uint8_t gl_charset;
    uint8_t single_shift;
    uint8_t gsets[4];
    uint16_t attrs;
    uint32_t foreground;
    uint32_t background;
} TermSavedCursor;

typedef struct TermSavedSgr {
    uint32_t mask;
    bool save_foreground;
    bool save_background;
    uint16_t attrs;
    uint32_t foreground;
    uint32_t background;
} TermSavedSgr;

#define TERM_XTSAVE_SLOTS 34u
#define TERM_SGR_STACK_SIZE 10u

typedef struct TermPaletteSnapshot {
    uint8_t palette[256][3];
    uint8_t foreground_rgb[3];
    uint8_t background_rgb[3];
    uint8_t cursor_rgb[3];
} TermPaletteSnapshot;

typedef struct TermPaletteStack {
    TermPaletteSnapshot snapshots[10];
    uint8_t used;
    uint8_t last;
} TermPaletteStack;

#include "core/sixel.h"

#define TERM_IMAGE_MAX_PLACEMENTS 16u

typedef struct TermImagePlacement {
    bool used;
    uint32_t logical_row;
    uint16_t column;
    uint16_t rows_span;
    uint16_t cols_span;
    uint32_t image_id;
    bool span_pending;
} TermImagePlacement;

/* An exact candidate for periodic, printable CRLF output. Partial records
   always go through the parser, even after the retained rows converge. */
typedef struct TermLineRun {
    uint8_t bytes[514];
    uint16_t length;
    uint16_t prefix;
    uint16_t height;
    uint32_t filled;
    uint32_t start_epoch;
    bool ascii_row;
} TermLineRun;

/* Equal history rows one record apart may share immutable storage. References
   to graphemes and links are still counted once per logical row. */
typedef struct TermHistoryLine {
    uint16_t owners;
    uint16_t capacity;
    TermCell cells[];
} TermHistoryLine;

struct TermTerminal {
    uint16_t columns;
    uint16_t rows;
    uint16_t max_columns;
    uint16_t max_rows;
    uint16_t cap_columns;
    uint16_t cap_rows;
    uint16_t scrollback_limit;
    uint16_t scrollback_count;
    uint16_t scrollback_start;
    uint32_t scrollback_epoch;
    TermLineRun line_run;

    TermCell *normal_screen;
    uint16_t *normal_order;
    uint8_t *normal_wrapped;
    /* the alternate screen is allocated lazily on first use: most sessions
       never run a fullscreen program, and the backing store grows with the
       largest window ever shown, so an unused alternate screen is pure
       waste. NULL means "never used"; content is fresh blank either way. */
    TermCell *alternate_screen;
    uint16_t *alternate_order;
    uint8_t *alternate_wrapped;
    TermCell *screen;
    uint16_t *screen_order;
    uint8_t *screen_wrapped;
    TermCell blank_run[128];
    /* Slots can share immutable rows. Only the significant prefix is
       stored; trailing never-written cells read back as blank padding. */
    TermHistoryLine **scrollback;
    uint16_t *scrollback_length;
    uint8_t *scrollback_wrapped;

    TermScreen active_screen;
    TermCellPoint cursor;
    TermCellPoint normal_cursor;
    TermCellPoint alternate_cursor;
    TermSavedCursor saved_normal;
    TermSavedCursor saved_alternate;
    bool wrap_pending;
    bool normal_wrap_pending;
    bool alternate_wrap_pending;
    TermMode modes;
    int8_t modify_key_modes[8];
    uint8_t kitty_keyboard_flags[2];
    uint8_t kitty_keyboard_stack[2][TERM_KITTY_KEYBOARD_STACK_SIZE];
    uint8_t kitty_keyboard_stack_count[2];
    uint8_t decsace;
    uint8_t modify_key_ignore[8];
    uint8_t format_key_modes[8];
    uint8_t xt_saved_modes[TERM_XTSAVE_SLOTS];
    TermCursorStyle cursor_style;
    bool cursor_blink;
    uint8_t gsets[4];
    uint8_t gl_charset;
    uint8_t single_shift;
    uint8_t tab_stops[1024u / 8u];
    bool ambiguous_width_wide;
    uint16_t scroll_top;
    uint16_t scroll_bottom;
    uint16_t left_margin;
    uint16_t right_margin;
    uint8_t margin_options;
    uint8_t checksum_mode;
    bool color_scheme_dark;

    TermCell pen;
    TermSavedSgr sgr_stack[TERM_SGR_STACK_SIZE];
    uint8_t sgr_stack_count;
    TermParser parser;
    TermGraphemeEntry graphemes[TERM_COMPOSED_POOL_SIZE];
    uint16_t grapheme_hash_buckets[TERM_COMPOSED_HASH_SIZE];
    uint16_t grapheme_free[TERM_COMPOSED_POOL_SIZE];
    uint16_t grapheme_free_count;
    TermHyperlinkEntry hyperlinks[TERM_HYPERLINK_POOL_SIZE];
    uint16_t live_links;

    uint8_t output[TERM_OUTPUT_CAPACITY];
    size_t output_length;
    char osc52_text[TERM_OSC52_CAPACITY + 1u];
    uint16_t osc52_length;
    uint8_t osc52_targets;
    TermImagePlacement image_placements[TERM_IMAGE_MAX_PLACEMENTS];
    uint8_t *image_chunk_buffer;
    size_t image_chunk_length;
    size_t image_chunk_capacity;
    uint32_t image_chunk_id;
    uint16_t image_chunk_rows;
    uint16_t image_chunk_cols;
    char image_chunk_medium;
    uint8_t *image_event_buffer;
    size_t image_event_length;
    SixelDecoder sixel_decoder;
    bool sixel_active;
    uint8_t *sixel_rgba;
    int sixel_width;
    int sixel_height;
    bool image_event_sixel;
    uint32_t sixel_id_counter;
    uint32_t image_event_id;
    bool image_event_direct;
    char notification_text[256];
    uint8_t progress_state;
    uint8_t progress_value;
    char working_directory[1024];
    uint32_t events;
    uint8_t palette[256][3];
    uint8_t base_palette[256][3];
    /* entries explicitly set by the application via OSC4 — theme seeding
       is initialization and must never clobber application state, however
       late the seed arrives relative to shell output */
    uint32_t palette_modified[8];
    bool foreground_modified;
    bool background_modified;
    bool cursor_modified;
    uint8_t foreground_rgb[3];
    uint8_t background_rgb[3];
    uint8_t base_foreground_rgb[3];
    uint8_t base_background_rgb[3];
    uint8_t cursor_rgb[3];
    uint8_t base_cursor_rgb[3];
    TermPaletteStack *palette_stack;
    char title[TERM_TITLE_CAPACITY];
    char title_stack[TERM_TITLE_STACK_SIZE][TERM_TITLE_CAPACITY];
    uint8_t title_stack_count;
    uint32_t prompt_marks[256];
    uint16_t prompt_mark_count;
    TermCommandRecord command_records[64];
    uint8_t command_record_start;
    uint8_t command_record_count;
};

void terminal_assign_cell(TermTerminal *terminal, uint16_t row, uint16_t column, TermCell cell);
uint32_t terminal_compose_scalars(TermTerminal *terminal, const uint32_t *scalars, size_t length);
void terminal_break_grapheme(TermTerminal *terminal);
static inline int terminal_scalar_width(const TermTerminal *terminal, uint32_t scalar)
{
    if (scalar >= 0x20u && scalar < 0x7fu) {
        return 1;
    }
    int width = term_unicode_width(scalar);
    if (width == 1 && terminal != NULL && terminal->ambiguous_width_wide &&
        term_unicode_ambiguous_width(scalar)) {
        return 2;
    }
    return width;
}

static inline bool terminal_composed_scalar(TermScalar scalar)
{
    return scalar >= TERM_COMPOSED_BASE && scalar < TERM_COMPOSED_BASE + TERM_COMPOSED_POOL_SIZE;
}

static inline uint32_t terminal_grapheme_hash(const uint32_t *scalars, size_t length)
{
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < length; i++) {
        hash ^= scalars[i];
        hash *= 16777619u;
    }
    return hash & (TERM_COMPOSED_HASH_SIZE - 1u);
}

static inline void terminal_grapheme_hash_insert(TermTerminal *terminal, uint16_t index)
{
    TermGraphemeEntry *entry = &terminal->graphemes[index];
    uint32_t bucket = terminal_grapheme_hash(entry->scalars, entry->length);
    entry->hash_next = terminal->grapheme_hash_buckets[bucket];
    terminal->grapheme_hash_buckets[bucket] = (uint16_t)(index + 1u);
}

static inline void terminal_grapheme_hash_remove(TermTerminal *terminal, uint16_t index)
{
    TermGraphemeEntry *entry = &terminal->graphemes[index];
    uint32_t bucket = terminal_grapheme_hash(entry->scalars, entry->length);
    uint16_t *link = &terminal->grapheme_hash_buckets[bucket];
    while (*link != 0) {
        uint16_t current = (uint16_t)(*link - 1u);
        if (current == index) {
            *link = entry->hash_next;
            entry->hash_next = 0;
            return;
        }
        link = &terminal->graphemes[current].hash_next;
    }
}

static inline void terminal_grapheme_ref(TermTerminal *terminal, TermScalar scalar)
{
    if (!terminal_composed_scalar(scalar)) {
        return;
    }
    terminal->graphemes[scalar - TERM_COMPOSED_BASE].references++;
}

static inline void terminal_grapheme_unref(TermTerminal *terminal, TermScalar scalar)
{
    if (!terminal_composed_scalar(scalar)) {
        return;
    }
    uint16_t index = (uint16_t)(scalar - TERM_COMPOSED_BASE);
    TermGraphemeEntry *entry = &terminal->graphemes[index];
    if (entry->references != 0) {
        entry->references--;
    }
    if (entry->references == 0 && entry->length != 0) {
        terminal_grapheme_hash_remove(terminal, index);
        entry->length = 0;
        entry->hash_next = 0;
        if (terminal->grapheme_free_count < TERM_COMPOSED_POOL_SIZE) {
            terminal->grapheme_free[terminal->grapheme_free_count++] = index;
        }
    }
}

static inline void terminal_hyperlink_ref(TermTerminal *terminal, uint16_t hyperlink)
{
    if (hyperlink != 0 && hyperlink <= TERM_HYPERLINK_POOL_SIZE) {
        if (terminal->hyperlinks[hyperlink - 1].references++ == 0) terminal->live_links++;
    }
}

static inline void terminal_hyperlink_unref(TermTerminal *terminal, uint16_t hyperlink)
{
    if (hyperlink == 0 || hyperlink > TERM_HYPERLINK_POOL_SIZE) {
        return;
    }
    TermHyperlinkEntry *entry = &terminal->hyperlinks[hyperlink - 1];
    if (entry->references != 0 && --entry->references == 0) {
        terminal->live_links--;
        entry->length = 0;
        entry->uri[0] = '\0';
    }
}

static inline bool terminal_has_shared_cells(const TermTerminal *terminal)
{
    return terminal->live_links != 0 || terminal->grapheme_free_count != TERM_COMPOSED_POOL_SIZE;
}

static inline void terminal_cell_ref(TermTerminal *terminal, TermCell cell)
{
    terminal_grapheme_ref(terminal, cell.scalar);
    terminal_hyperlink_ref(terminal, cell.hyperlink);
}

static inline void terminal_cell_unref(TermTerminal *terminal, TermCell cell)
{
    terminal_grapheme_unref(terminal, cell.scalar);
    terminal_hyperlink_unref(terminal, cell.hyperlink);
}

size_t terminal_index(const TermTerminal *terminal, uint16_t row, uint16_t column);
TermCell terminal_blank_like(const TermTerminal *terminal);

/* allocate the alternate screen backing store on first use, cleared to
   blanks exactly as term_new would have left it. returns false on
   allocation failure; callers treat that as "stay on the normal screen",
   which is the documented xterm behavior for failed mode switches. */
bool terminal_ensure_alternate_screen(TermTerminal *terminal);

/* A variable-length log can reuse its widest recent line in each slot.
   Shrink on a substantial drop, and always release empty/cleared rows. */
static inline void scrollback_line_reset(TermTerminal *terminal, uint16_t slot, uint16_t reuse_width)
{
    TermHistoryLine *line = terminal->scrollback[slot];
    if (line != NULL) {
        uint16_t width = terminal->scrollback_length[slot];
        if (terminal_has_shared_cells(terminal)) {
            for (uint16_t column = 0; column < width; column++) {
                terminal_cell_unref(terminal, line->cells[column]);
            }
        }
        if (line->owners != 1 || reuse_width == 0 ||
            reuse_width > line->capacity || line->capacity > 2u * reuse_width) {
            if (--line->owners == 0) free(line);
            terminal->scrollback[slot] = NULL;
        }
    }
    terminal->scrollback_length[slot] = 0;
    terminal->scrollback_wrapped[slot] = 0;
}

static inline void scrollback_line_release(TermTerminal *terminal, uint16_t slot)
{
    scrollback_line_reset(terminal, slot, 0);
}

/* significant width of a row: cells past the last drawn cell are blank
   padding — they were never written, so dropping them loses no information
   (erased or colored regions are written cells and stay drawn). */
static inline uint16_t scrollback_significant_width(const TermCell *cells, uint16_t width)
{
    while (width > 0 && !cells[width - 1u].drawn) width--;
    return width;
}

/* store cells[0,width) as the line at slot, trimmed to significant width.
   Reflow retains the source. Scrolling transfers ownership of exactly
   the returned prefix and immediately overwrites the source with blanks. */
static inline uint16_t scrollback_line_store(TermTerminal *terminal, uint16_t slot,
                                             const TermCell *cells, uint16_t width,
                                             uint8_t wrapped, bool transfer)
{
    uint16_t significant = scrollback_significant_width(cells, width);
    uint16_t period = terminal->line_run.height;
    if (transfer && significant != 0 && terminal->line_run.length != 0 &&
        terminal->line_run.filled >= terminal->rows && period != 0 && period < terminal->scrollback_count) {
        uint16_t prev = (uint16_t)((slot < period ? slot + terminal->scrollback_limit : slot) - period);
        TermHistoryLine *last = terminal->scrollback[prev];
        if (terminal->scrollback_length[prev] == significant &&
            last->cells[0].scalar == cells[0].scalar &&
            memcmp(last->cells, cells, (size_t)significant * sizeof(*cells)) == 0) {
            scrollback_line_release(terminal, slot);
            last->owners++;
            terminal->scrollback[slot] = last;
            terminal->scrollback_length[slot] = significant;
            terminal->scrollback_wrapped[slot] = wrapped;
            return significant;
        }
    }
    scrollback_line_reset(terminal, slot, significant);
    if (significant != 0) {
        TermHistoryLine *line = terminal->scrollback[slot];
        if (line == NULL) {
            line = malloc(sizeof(*line) + (size_t)significant * sizeof(TermCell));
            if (line != NULL) {
                line->owners = 1;
                line->capacity = significant;
            }
        }
        if (line == NULL) {
            /* allocation failure: degrade to an empty line rather than
               corrupting the ring — scrollback is best-effort history */
            terminal->line_run.length = 0;
            return 0;
        }
        if (!transfer) {
            for (uint16_t column = 0; column < significant; column++) {
                terminal_cell_ref(terminal, cells[column]);
            }
        }
        memcpy(line->cells, cells, (size_t)significant * sizeof(TermCell));
        terminal->scrollback[slot] = line;
        terminal->scrollback_length[slot] = significant;
    }
    terminal->scrollback_wrapped[slot] = wrapped;
    return significant;
}

void terminal_clear_cell(TermTerminal *terminal, uint16_t row, uint16_t column);
void terminal_clear_range(TermTerminal *terminal, uint16_t row, uint16_t first, uint16_t last);
void terminal_clear_row(TermTerminal *terminal, uint16_t row);
void terminal_reset_row_lengths(TermTerminal *terminal);
void terminal_put_scalar(TermTerminal *terminal, uint32_t scalar);
size_t terminal_put_ascii(TermTerminal *terminal, const uint8_t *bytes, size_t length);
void terminal_line_feed(TermTerminal *terminal);
void terminal_reverse_index(TermTerminal *terminal);
void terminal_carriage_return(TermTerminal *terminal);
void terminal_backspace(TermTerminal *terminal);
bool terminal_cursor_back_one(TermTerminal *terminal);
void terminal_tab(TermTerminal *terminal);
bool terminal_tab_stop_get(const TermTerminal *terminal, uint16_t column);
void terminal_tab_stop_set(TermTerminal *terminal, uint16_t column, bool enabled);
void terminal_save_cursor(TermTerminal *terminal);
void terminal_restore_cursor(TermTerminal *terminal);
void terminal_soft_reset(TermTerminal *terminal);
void terminal_execute_csi(TermTerminal *terminal, uint8_t final);
void terminal_execute_osc(TermTerminal *terminal, const uint8_t *bytes, size_t length, bool truncated);
void terminal_execute_apc(TermTerminal *terminal, const uint8_t *bytes, size_t length, bool truncated);
void terminal_discard_image_chunks(TermTerminal *terminal);
void terminal_finish_sixel(TermTerminal *terminal);
void terminal_execute_dcs(TermTerminal *terminal, const uint8_t *bytes, size_t length, bool truncated);
void terminal_queue_output(TermTerminal *terminal, const char *bytes);
void terminal_parser_byte(TermTerminal *terminal, uint8_t byte);

void grid_scroll_up(TermTerminal *terminal, uint16_t amount);
void grid_scroll_down(TermTerminal *terminal, uint16_t amount);
void grid_insert_lines(TermTerminal *terminal, uint16_t amount);
void grid_delete_lines(TermTerminal *terminal, uint16_t amount);
void grid_insert_cells(TermTerminal *terminal, uint16_t amount);
void grid_delete_cells(TermTerminal *terminal, uint16_t amount);
void grid_erase_cells(TermTerminal *terminal, uint16_t amount);
void grid_clear_scrollback(TermTerminal *terminal);
/* Borrow the stored prefix only; absent trailing columns are default blanks. */
const TermCell *terminal_history_span(const TermTerminal *terminal, uint16_t line, uint16_t *length);
void grid_shift_columns(TermTerminal *terminal, uint16_t amount, bool left);
void grid_shift_columns_at(TermTerminal *terminal, uint16_t amount, bool left, uint16_t first_column);
void terminal_back_index(TermTerminal *terminal);
void terminal_forward_index(TermTerminal *terminal);
void grid_normalize_wide_row(TermTerminal *terminal, uint16_t row);

#endif
