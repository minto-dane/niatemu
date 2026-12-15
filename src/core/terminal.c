#include "core/core_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void tab_stops_reset(TermTerminal *terminal);

static bool valid_config(const TermConfig *config)
{
    return config != NULL && config->columns > 0 && config->rows > 0 &&
           config->max_columns >= config->columns && config->max_rows >= config->rows &&
           config->max_columns <= 2048 && config->max_rows <= 1024;
}

static void set_error(TermError *error_out, TermError error)
{
    if (error_out != NULL) {
        *error_out = error;
    }
}

static void terminal_initialize_colors(TermTerminal *terminal)
{
    static const uint8_t ansi16[16][3] = {
        {0x00, 0x00, 0x00}, {0xcc, 0x00, 0x00}, {0x00, 0xcc, 0x00}, {0xcc, 0xcc, 0x00},
        {0x00, 0x00, 0xee}, {0xcc, 0x00, 0xcc}, {0x00, 0xcc, 0xcc}, {0xcc, 0xcc, 0xcc},
        {0x77, 0x77, 0x77}, {0xff, 0x00, 0x00}, {0x00, 0xff, 0x00}, {0xff, 0xff, 0x00},
        {0x5c, 0x5c, 0xff}, {0xff, 0x00, 0xff}, {0x00, 0xff, 0xff}, {0xff, 0xff, 0xff},
    };
    memcpy(terminal->palette, ansi16, sizeof(ansi16));
    static const uint8_t levels[6] = {0, 95, 135, 175, 215, 255};
    for (unsigned index = 16; index <= 231u; index++) {
        unsigned cube = index - 16u;
        terminal->palette[index][0] = levels[cube / 36u];
        terminal->palette[index][1] = levels[(cube / 6u) % 6u];
        terminal->palette[index][2] = levels[cube % 6u];
    }
    for (unsigned index = 232; index <= 255u; index++) {
        uint8_t level = (uint8_t)(8u + (index - 232u) * 10u);
        terminal->palette[index][0] = terminal->palette[index][1] = terminal->palette[index][2] = level;
    }
    memcpy(terminal->base_palette, terminal->palette, sizeof(terminal->palette));
    terminal->foreground_rgb[0] = terminal->foreground_rgb[1] = terminal->foreground_rgb[2] = 0xdd;
    terminal->background_rgb[0] = terminal->background_rgb[1] = terminal->background_rgb[2] = 0x00;
    memcpy(terminal->base_foreground_rgb, terminal->foreground_rgb, sizeof(terminal->foreground_rgb));
    memcpy(terminal->base_background_rgb, terminal->background_rgb, sizeof(terminal->background_rgb));
    memcpy(terminal->cursor_rgb, terminal->foreground_rgb, sizeof(terminal->cursor_rgb));
    memcpy(terminal->base_cursor_rgb, terminal->cursor_rgb, sizeof(terminal->cursor_rgb));
}

TermTerminal *term_new(const TermConfig *config, TermError *error_out)
{
    if (!valid_config(config)) {
        set_error(error_out, TERM_ERROR_INVALID_CONFIG);
        return NULL;
    }

    TermTerminal *terminal = calloc(1, sizeof(*terminal));
    if (terminal == NULL) {
        set_error(error_out, TERM_ERROR_ALLOCATION);
        return NULL;
    }

    terminal_initialize_colors(terminal);
    terminal->columns = config->columns;
    terminal->rows = config->rows;
    /* backing store starts at the initial size and grows on demand in
       term_resize; max_columns/max_rows are the allocation stride, while
       cap_columns/cap_rows are the hard validation limits. This keeps small
       windows cheap even when much larger sizes are permitted. */
    terminal->max_columns = config->columns;
    terminal->max_rows = config->rows;
    terminal->cap_columns = config->max_columns;
    terminal->cap_rows = config->max_rows;
    terminal->scrollback_limit = config->scrollback_lines;
    terminal->ambiguous_width_wide = config->ambiguous_width_wide;
    terminal->scroll_bottom = (uint16_t)(config->rows - 1);
    terminal->right_margin = (uint16_t)(config->columns - 1);
    terminal->margin_options = 7;
    terminal->color_scheme_dark = true;

    size_t screen_count = (size_t)terminal->max_columns * terminal->max_rows;
    terminal->normal_screen = calloc(screen_count, sizeof(TermCell));
    terminal->normal_order = calloc(terminal->max_rows, sizeof(uint16_t));
    terminal->normal_wrapped = calloc(terminal->max_rows, sizeof(uint8_t));
    terminal->alternate_order = calloc(terminal->max_rows, sizeof(uint16_t));
    terminal->alternate_wrapped = calloc(terminal->max_rows, sizeof(uint8_t));
    terminal->screen = terminal->normal_screen;
    terminal->screen_order = terminal->normal_order;
    terminal->screen_wrapped = terminal->normal_wrapped;
    terminal->scrollback = calloc(terminal->scrollback_limit == 0 ? 1u : terminal->scrollback_limit, sizeof(*terminal->scrollback));
    terminal->scrollback_length = calloc(terminal->scrollback_limit, sizeof(uint16_t));
    terminal->scrollback_wrapped = calloc(terminal->scrollback_limit, sizeof(uint8_t));
    if (terminal->normal_screen == NULL || terminal->normal_order == NULL || terminal->normal_wrapped == NULL ||
        terminal->alternate_order == NULL || terminal->alternate_wrapped == NULL ||
        (terminal->scrollback_limit != 0 && (terminal->scrollback == NULL || terminal->scrollback_length == NULL ||
         terminal->scrollback_wrapped == NULL))) {
        term_free(terminal);
        set_error(error_out, TERM_ERROR_ALLOCATION);
        return NULL;
    }

    terminal->pen.scalar = ' ';
    terminal->pen.width = 1;
    terminal->pen.continuation = false;
    terminal->pen.hyperlink = 0;
    terminal->pen.attrs = TERM_ATTR_NONE;
    terminal->pen.foreground = 0;
    terminal->pen.background = 0;
    for (unsigned set = 0; set < 4u; set++) {
        terminal->gsets[set] = 'B';
    }

    terminal->grapheme_free_count = TERM_COMPOSED_POOL_SIZE;
    for (uint16_t i = 0; i < TERM_COMPOSED_POOL_SIZE; i++) {
        terminal->grapheme_free[i] = i;
    }

    terminal->modes = TERM_MODE_AUTOWRAP | TERM_MODE_CURSOR_VISIBLE | TERM_MODE_CURSOR_BLINK_CONTROL | TERM_MODE_ALTERNATE_SCREEN_SWITCH;
    terminal->cursor_blink = true;
    for (unsigned category = 0; category < 8u; category++) {
        terminal->modify_key_modes[category] = category == 1u || category == 2u ? 2 : 0;
    }
    for (uint16_t row = 0; row < terminal->max_rows; row++) {
        terminal->normal_order[row] = row;
        terminal->alternate_order[row] = row;
    }
    for (uint16_t row = 0; row < terminal->max_rows; row++) {
        terminal_clear_row(terminal, row);
    }
    /* the alternate screen starts unallocated; first use clears it */

    tab_stops_reset(terminal);
    term_utf8_reset(&terminal->parser.utf8);
    set_error(error_out, TERM_ERROR_NONE);
    return terminal;
}

void term_free(TermTerminal *terminal)
{
    if (terminal == NULL) {
        return;
    }
    free(terminal->image_chunk_buffer);
    free(terminal->image_event_buffer);
    free(terminal->sixel_rgba);
    free(terminal->sixel_decoder.indices);
    terminal->sixel_decoder.indices = NULL;
    free(terminal->normal_screen);
    free(terminal->normal_order);
    free(terminal->normal_wrapped);
    free(terminal->alternate_screen);
    free(terminal->alternate_order);
    free(terminal->alternate_wrapped);
    if (terminal->scrollback != NULL) {
        /* cell references inside scrollback lines are not released here on
           purpose: the pools die with the terminal, so per-cell unref would
           be pure cost. the memory itself must still be returned. */
        for (uint16_t slot = 0; slot < terminal->scrollback_limit; slot++) {
            TermHistoryLine *line = terminal->scrollback[slot];
            if (line != NULL && --line->owners == 0) free(line);
        }
    }
    free(terminal->scrollback);
    free(terminal->scrollback_length);
    free(terminal->scrollback_wrapped);
    free(terminal->palette_stack);
    free(terminal);
}

/* Learn a ground-state text suffix ending in a full-screen scroll.
   The first occurrence may have started anywhere; only subsequent,
   byte-identical copies starting on a fresh row count toward convergence. */
static void remember_line(TermTerminal *t, const uint8_t *bytes, size_t length)
{
    TermLineRun *run = &t->line_run;
    if (length <= 2 || length > sizeof(run->bytes) ||
        t->active_screen != TERM_SCREEN_NORMAL || t->cursor.column != 0 ||
        t->cursor.row + 1 != t->rows || t->scroll_top != 0 || t->scroll_bottom + 1 != t->rows ||
        (t->modes & (TERM_MODE_AUTOWRAP | TERM_MODE_INSERT | TERM_MODE_LEFT_RIGHT_MARGINS)) != TERM_MODE_AUTOWRAP ||
        t->single_shift != 0 || t->gsets[t->gl_charset & 3u] == '0' || t->pen.hyperlink != 0 ||
        t->scrollback_limit == 0 || t->grapheme_free_count < length) return;
    memcpy(run->bytes, bytes, length);
    run->length = (uint16_t)length;
    run->prefix = 0;
    run->height = 0;
    run->filled = 0;
    run->start_epoch = t->scrollback_epoch;
    run->ascii_row = false;
}

/* Shell integration leaves command records in the ring even after their
   rows have been evicted. Skip whole periods only once another eviction
   cannot move a mark or change any of those records. */
static bool scroll_metadata_stable(const TermTerminal *t)
{
    if (t->prompt_mark_count != 0 || term_image_placement_count(t) != 0) return false;
    for (unsigned i = 0; i < t->command_record_count; i++) {
        const TermCommandRecord *record = &t->command_records[(t->command_record_start + i) % 64u];
        if (record->prompt_row != 0 || record->valid_mask != 0) return false;
    }
    return true;
}

static size_t parse_bytes(TermTerminal *terminal, const uint8_t *bytes, size_t length, bool learn)
{
    size_t i = 0;
    size_t start = 0;
    while (i < length) {
        if (terminal->parser.state == TERM_PARSER_GROUND &&
            terminal->parser.utf8.needed == 0 &&
            bytes[i] >= 0x20 && bytes[i] <= 0x7e) {
            size_t consumed = terminal_put_ascii(terminal, bytes + i, length - i);
            if (consumed == 0) {
                terminal_put_scalar(terminal, bytes[i]);
                consumed = 1;
            }
            i += consumed;
            continue;
        }
        if (learn && bytes[i] == '\r' && i + 1 < length && bytes[i + 1] == '\n' &&
            terminal->parser.state == TERM_PARSER_GROUND && terminal->parser.utf8.needed == 0) {
            bool scrolled = terminal->cursor.row == terminal->scroll_bottom;
            terminal_parser_byte(terminal, '\r');
            terminal_parser_byte(terminal, '\n');
            i += 2;
            if (scrolled) remember_line(terminal, bytes + start, i - start);
            if (terminal->line_run.length != 0) return i;
            start = i;
            continue;
        }
        /* Keep UTF-8 in the candidate, but never include a control,
           escape sequence or a trailing fragment of an earlier scalar. */
        bool text = bytes[i] >= 0x80 && terminal->parser.state == TERM_PARSER_GROUND &&
                    (i != start || terminal->parser.utf8.needed == 0);
        terminal_parser_byte(terminal, bytes[i]);
        i++;
        if (!text) start = i;
    }
    return length;
}

/* The preceding line was parsed at bottom-left and followed by CRLF.
   Its successor is blank. Keep REP and grapheme state exactly as they
   were after the previous CRLF and advance the real history ring. */
static void copy_previous_line(TermTerminal *terminal)
{
    uint16_t bottom = terminal->scroll_bottom;
    TermCell *dst = terminal->screen + terminal_index(terminal, bottom, 0);
    const TermCell *src = terminal->screen + terminal_index(terminal, (uint16_t)(bottom - 1u), 0);
    memcpy(dst, src, (size_t)terminal->columns * sizeof(*dst));
    if (terminal_has_shared_cells(terminal)) {
        for (uint16_t c = 0; c < terminal->columns; c++) terminal_cell_ref(terminal, dst[c]);
    }
    terminal_line_feed(terminal);
}

/* Many logs have changing counters or timestamps surrounded by the
   same text. On a fresh row, copy a known single-width template and
   patch only the changed span. Never speculate past a control byte. */
static bool put_similar_line(TermTerminal *t, const uint8_t *bytes)
{
    TermLineRun *run = &t->line_run;
    size_t width = run->length - 2u;
    if (width > t->columns || bytes[width] != '\r' || bytes[width + 1u] != '\n') return false;
    size_t left = 0, right = width;
    if (run->ascii_row) {
        while (right - left >= 8 && memcmp(run->bytes + left, bytes + left, 8) == 0) left += 8;
        while (right - left >= 8 && memcmp(run->bytes + right - 8, bytes + right - 8, 8) == 0) right -= 8;
    }
    for (size_t i = left; i < right; i++)
        if (bytes[i] < 0x20 || bytes[i] > 0x7e) return false;

    uint16_t bottom = t->scroll_bottom;
    TermCell *dst = t->screen + terminal_index(t, bottom, 0);
    if (left != 0 || right != width) {
        const TermCell *src = t->screen + terminal_index(t, (uint16_t)(bottom - 1u), 0);
        memcpy(dst, src, width * sizeof(*dst));
    }
    /* CRLF scrolled a row of width-one blanks with the current pen. */
    for (size_t i = left; i < right; i++) {
        dst[i].scalar = bytes[i];
        dst[i].drawn = true;
    }
    memcpy(run->bytes + left, bytes + left, right - left);
    t->parser.repeat_scalars[0] = bytes[width - 1u];
    t->parser.repeat_length = 1;
    run->height = 1;
    run->filled = 1;
    run->ascii_row = t->rows > 1;
    terminal_line_feed(t);
    return true;
}

static size_t write_records(TermTerminal *terminal, const uint8_t *bytes, size_t length)
{
    TermLineRun *run = &terminal->line_run;
    size_t i = 0;
    while (i < length) {
        if (run->length != 0) {
            size_t n = (size_t)run->length - run->prefix;
            if (n > length - i) n = length - i;
            if (memcmp(bytes + i, run->bytes + run->prefix, n) == 0) {
                uint32_t retained = (uint32_t)terminal->rows + terminal->scrollback_limit;
                if (n == run->length && run->filled >= retained) {
                    /* The complete screen and history now repeat with this
                       period, including wrap flags, pen, REP and cursor.
                       Their logical contents do not change on a whole
                       period. Only the observable epoch and events do. */
                    /* Double the verified prefix. Even a mismatch near the
                       end of a large batch costs at most one extra pass. */
                    size_t periods = 1;
                    if (length - i >= 2u * n) {
                        size_t available = (length - i) / n;
                        while (periods < available) {
                            size_t add = periods < available - periods ? periods : available - periods;
                            if (memcmp(bytes + i, bytes + i + n, add * run->length) != 0) break;
                            periods += add;
                            n = periods * run->length;
                        }
                    }
                    terminal->scrollback_epoch += (uint32_t)periods * run->height;
                    terminal->events |= TERM_EVENT_SCREEN_CHANGED | TERM_EVENT_CURSOR_CHANGED |
                                        TERM_EVENT_SCROLLBACK_CHANGED;
                } else {
                    if (n == run->length && run->height == 1 && terminal->rows > 1)
                        copy_previous_line(terminal);
                    else
                        parse_bytes(terminal, bytes + i, n, false);
                    run->prefix = (uint16_t)(run->prefix + n);
                    if (run->prefix == run->length) {
                        run->prefix = 0;
                        if (run->filled < retained) {
                            /* Measure actual wraps, including wide glyphs,
                               combining marks and split UTF-8 input. */
                            if (run->height == 0)
                                run->height = (uint16_t)(terminal->scrollback_epoch - run->start_epoch);
                            run->filled += run->height;
                            if (run->filled >= retained && !scroll_metadata_stable(terminal))
                                run->length = 0;
                        }
                    }
                }
                i += n;
                continue;
            }
            if (n == run->length && put_similar_line(terminal, bytes + i)) {
                i += n;
                continue;
            }
            run->length = 0;
        }
        i += parse_bytes(terminal, bytes + i, length - i, true);
    }
    return length;
}

size_t term_write(TermTerminal *terminal, const uint8_t *bytes, size_t length)
{
    if (terminal == NULL || bytes == NULL) return 0;
    const TermLineRun *run = &terminal->line_run;
    if (length != 0 && length == run->length && run->prefix == 0 &&
        run->filled >= (uint32_t)terminal->rows + terminal->scrollback_limit &&
        memcmp(run->bytes, bytes, length) == 0) {
        terminal->scrollback_epoch += run->height;
        terminal->events |= TERM_EVENT_SCREEN_CHANGED | TERM_EVENT_CURSOR_CHANGED |
                            TERM_EVENT_SCROLLBACK_CHANGED;
        return length;
    }
    return write_records(terminal, bytes, length);
}

static void resize_grid_storage(TermTerminal *terminal, TermCell *buffer, uint16_t *order, uint8_t *wrapped,
                                uint16_t columns, uint16_t rows, uint16_t source_offset,
                                uint16_t output_offset, uint16_t pulled_lines)
{
    size_t capacity = (size_t)terminal->max_columns * terminal->max_rows;
    TermCell *copy = calloc(capacity, sizeof(TermCell));
    uint8_t *copy_wrapped = calloc(terminal->max_rows, sizeof(uint8_t));
    if (copy == NULL || copy_wrapped == NULL) {
        free(copy);
        free(copy_wrapped);
        return;
    }

    TermCell blank = terminal_blank_like(terminal);
    for (size_t i = 0; i < capacity; i++) {
        copy[i] = blank;
    }

    uint16_t common_columns = columns < terminal->columns ? columns : terminal->columns;
    for (uint16_t out_row = 0; out_row < pulled_lines && out_row < rows; out_row++) {
        uint32_t logical = (uint32_t)terminal->scrollback_count - (uint32_t)pulled_lines + (uint32_t)out_row;
        uint16_t slot = (uint16_t)((terminal->scrollback_start + logical) % terminal->scrollback_limit);
        const TermHistoryLine *line = terminal->scrollback[slot];
        uint16_t width = terminal->scrollback_length[slot];
        uint16_t copy_columns = columns < width ? columns : width;
        if (line != NULL) {
            for (uint16_t column = 0; column < copy_columns; column++) {
                copy[(size_t)out_row * terminal->max_columns + column] = line->cells[column];
            }
        }
        copy_wrapped[out_row] = terminal->scrollback_wrapped[slot];
    }

    uint16_t available_rows = terminal->rows > source_offset ? (uint16_t)(terminal->rows - source_offset) : 0;
    uint16_t copy_rows = rows > output_offset ? (uint16_t)(rows - output_offset) : 0;
    if (copy_rows > available_rows) copy_rows = available_rows;
    for (uint16_t row = 0; row < copy_rows; row++) {
        uint16_t destination_row = (uint16_t)(output_offset + row);
        uint16_t source_row = (uint16_t)(source_offset + row);
        for (uint16_t column = 0; column < common_columns; column++) {
            copy[(size_t)destination_row * terminal->max_columns + column] =
                buffer[(size_t)order[source_row] * terminal->max_columns + column];
        }
        copy_wrapped[destination_row] = wrapped[order[source_row]];
    }

    for (size_t i = 0; i < capacity; i++) {
        terminal_cell_ref(terminal, copy[i]);
    }
    for (size_t i = 0; i < capacity; i++) {
        terminal_cell_unref(terminal, buffer[i]);
    }
    memcpy(buffer, copy, capacity * sizeof(TermCell));
    memcpy(wrapped, copy_wrapped, (size_t)terminal->max_rows * sizeof(uint8_t));
    free(copy);
    free(copy_wrapped);
    for (uint16_t row = 0; row < terminal->max_rows; row++) {
        order[row] = row;
    }
}

static TermImagePlacement *terminal_place_image(TermTerminal *terminal, uint32_t image_id,
                                                uint16_t rows_span, uint16_t cols_span);

typedef struct TermReflowRow {
    TermCell *cells;
    uint32_t unit_output_row;
    uint16_t width;
    uint16_t length;
    uint8_t wrapped;
} TermReflowRow;

static void reflow_snapshot_free(TermTerminal *terminal, TermReflowRow *rows, uint32_t count)
{
    if (rows == NULL) return;
    for (uint32_t row = 0; row < count; row++) {
        for (uint16_t column = 0; column < rows[row].width; column++) {
            terminal_cell_unref(terminal, rows[row].cells[column]);
        }
    }
    free(rows[0].cells);
    free(rows);
}

static TermReflowRow *reflow_snapshot_normal(TermTerminal *terminal, uint32_t *count_out)
{
    /* uint32: scrollback_limit + rows can exceed UINT16_MAX when large
       scrollback limits are configured — truncating the count here would
       silently drop rows from the reflow input */
    uint32_t count = (uint32_t)terminal->scrollback_count + terminal->rows;
    TermReflowRow *rows = calloc(count == 0 ? 1u : count, sizeof(*rows));
    if (rows == NULL) return NULL;
    size_t total_cells = 0;
    for (uint32_t row = 0; row < count; row++) {
        uint16_t width;
        if (row < terminal->scrollback_count) {
            uint16_t slot = (uint16_t)(((uint32_t)terminal->scrollback_start + row) % terminal->scrollback_limit);
            width = terminal->scrollback_length[slot];
        } else {
            width = terminal->columns;
        }
        if (width == 0) width = 1;
        rows[row].width = width;
        total_cells += width;
    }
    TermCell *cells = calloc(total_cells == 0 ? 1u : total_cells, sizeof(TermCell));
    if (cells == NULL) {
        free(rows);
        return NULL;
    }
    if (count == 0) {
        free(cells);
        *count_out = 0;
        return rows;
    }
    size_t offset = 0;
    for (uint32_t row = 0; row < count; row++) {
        rows[row].cells = cells + offset;
        offset += rows[row].width;
        const TermCell *source;
        if (row < terminal->scrollback_count) {
            uint16_t slot = (uint16_t)(((uint32_t)terminal->scrollback_start + row) % terminal->scrollback_limit);
            source = terminal->scrollback[slot] != NULL ? terminal->scrollback[slot]->cells : NULL;
            rows[row].wrapped = terminal->scrollback_wrapped[slot];
        } else {
            uint16_t screen_row = (uint16_t)(row - terminal->scrollback_count);
            source = &terminal->normal_screen[(size_t)terminal->normal_order[screen_row] * terminal->max_columns];
            rows[row].wrapped = terminal->normal_wrapped[terminal->normal_order[screen_row]];
        }
        uint16_t length = rows[row].width;
        if (source == NULL) {
            /* empty scrollback line: the width-1 slot exists only because the
               snapshot allocation is indexed by width; fill it with a blank */
            rows[row].length = 0;
            rows[row].cells[0] = terminal_blank_like(terminal);
            terminal_cell_ref(terminal, rows[row].cells[0]);
            continue;
        }
        while (length > 0 && !source[length - 1u].drawn) length--;
        rows[row].length = length;
        for (uint16_t column = 0; column < rows[row].width; column++) {
            rows[row].cells[column] = source[column];
            terminal_cell_ref(terminal, rows[row].cells[column]);
        }
    }
    *count_out = count;
    return rows;
}


/* iterate the linear cell stream of a wrapped unit: rows in a unit chain
   are concatenated into one logical stream, skipping fully consumed rows */
static bool reflow_next_cell(TermReflowRow *input, uint32_t row_end,
                             uint32_t *input_row, uint16_t *input_column, TermCell *out)
{
    while (*input_row < row_end && *input_column >= input[*input_row].length) {
        (*input_row)++;
        *input_column = 0;
    }
    if (*input_row >= row_end) return false;
    *out = input[*input_row].cells[*input_column];
    (*input_column)++;
    return true;
}

/* number of output positions a unit occupies at the given width, accounting
   for padding: a width-2 head must never straddle the wrap boundary, so when
   it would land on the last column a blank pad cell takes that column and the
   pair starts on the next row (xterm/kitty behavior) */
static uint32_t reflow_unit_positions(TermReflowRow *input, uint32_t first, uint32_t row_end,
                                      uint16_t columns)
{
    uint32_t input_row = first;
    uint16_t input_column = 0;
    uint32_t position = 0;
    TermCell cell;
    while (reflow_next_cell(input, row_end, &input_row, &input_column, &cell)) {
        if (columns > 1 && (position % columns) == columns - 1u &&
            cell.width == 2 && !cell.continuation) {
            position++;
        }
        position++;
    }
    return position;
}

static uint32_t reflow_measure(TermReflowRow *rows, uint32_t count, uint16_t columns)
{
    uint32_t output_row = 0;
    uint32_t row = 0;
    while (row < count) {
        uint32_t first = row;
        uint32_t length = 0;
        bool continues;
        do {
            length += rows[row].length;
            continues = rows[row].wrapped != 0;
            row++;
        } while (continues && row < count);
        uint32_t positions = length == 0 ? 0 : reflow_unit_positions(rows, first, row, columns);
        uint32_t output_rows = positions == 0 || columns == 0 ? 1u : (positions + columns - 1u) / columns;
        for (uint32_t i = first; i < row; i++) {
            rows[i].unit_output_row = output_row;
        }
        output_row += output_rows;
    }
    return output_row;
}

static void reflow_write_cell(TermTerminal *terminal, TermCell *screen_copy,
                              uint32_t relative_row, uint16_t column, TermCell cell,
                              uint16_t rows, uint16_t columns,
                              uint32_t scrollback_rows, uint16_t screen_start_row,
                              uint8_t *screen_wrapped, bool row_wrapped,
                              TermCell *scrollback_scratch)
{
    if (relative_row < scrollback_rows) {
        /* build the row in the scratch buffer and commit it as a trimmed
           variable-length line when the final column arrives — every output
           row is written full-width (padding blanks included), so the last
           column always comes */
        scrollback_scratch[column] = cell;
        if (column + 1u == columns) {
            scrollback_line_store(terminal, (uint16_t)relative_row, scrollback_scratch,
                                  columns, row_wrapped ? 1u : 0u, false);
        }
    } else {
        uint32_t visible = relative_row - scrollback_rows;
        if (visible < rows) {
            uint16_t screen_row = (uint16_t)(screen_start_row + visible);
            if (screen_row < rows) {
                screen_copy[(size_t)screen_row * terminal->max_columns + column] = cell;
                if (column + 1u == columns) {
                    screen_wrapped[screen_row] = row_wrapped ? 1u : 0u;
                }
            }
        }
    }
}

static bool reflow_normal_screen(TermTerminal *terminal, uint16_t columns, uint16_t rows,
                                 TermCellPoint *mapped_cursor)
{
    uint32_t input_count = 0;
    TermReflowRow *input = reflow_snapshot_normal(terminal, &input_count);
    if (input == NULL) return false;
    if (input_count == 0) {
        reflow_snapshot_free(terminal, input, input_count);
        return true;
    }

    TermCellPoint old_cursor = terminal->active_screen == TERM_SCREEN_NORMAL
        ? terminal->cursor : terminal->normal_cursor;
    uint32_t cursor_input_row = (uint32_t)terminal->scrollback_count +
        (old_cursor.row < terminal->rows ? old_cursor.row : (uint16_t)(terminal->rows - 1u));
    if (cursor_input_row < input_count && old_cursor.column + 1u > input[cursor_input_row].length) {
        input[cursor_input_row].length = old_cursor.column + 1u <= input[cursor_input_row].width
            ? (uint16_t)(old_cursor.column + 1u) : input[cursor_input_row].width;
    }

    /* trailing empty rows beyond the cursor carry no information; dropping
     * them prevents content being pushed into scrollback by meaningless
     * blank rows when the screen shrinks. the snapshot references must still
     * be released for the ORIGINAL row count below: a row whose visible
     * content was erased but which still carries shared cells (a composed
     * grapheme or hyperlink in a non-drawn cell) would otherwise leak one
     * reference per cell and corrupt the pool accounting */
    uint32_t snapshot_count = input_count;
    while (input_count > cursor_input_row + 1u && input_count > 1u) {
        const TermReflowRow *tail = &input[input_count - 1u];
        if (tail->length != 0 || tail->wrapped != 0) break;
        input_count--;
    }
    uint32_t total_output_rows = reflow_measure(input, input_count, columns);
    uint32_t capacity_rows = (uint32_t)terminal->scrollback_limit + rows;
    uint32_t dropped_rows = total_output_rows > capacity_rows ? total_output_rows - capacity_rows : 0;
    uint32_t remaining_rows = total_output_rows - dropped_rows;
    uint32_t scrollback_rows = remaining_rows > rows ? remaining_rows - rows : 0;
    if (scrollback_rows > terminal->scrollback_limit) scrollback_rows = terminal->scrollback_limit;
    /* top-anchor visible content: when the stream does not fill the screen,
     * rows keep their existing positions instead of shifting to the bottom
     * (matches xterm/kitty/foot behavior when the window grows). */
    uint16_t screen_start_row = 0;

    size_t capacity = (size_t)terminal->max_columns * terminal->max_rows;
    TermCell *screen_copy = calloc(capacity, sizeof(TermCell));
    uint8_t *screen_wrapped = calloc(terminal->max_rows, sizeof(uint8_t));
    TermCell *scrollback_scratch = calloc(columns == 0 ? 1u : columns, sizeof(TermCell));
    if (screen_copy == NULL || screen_wrapped == NULL || scrollback_scratch == NULL) {
        free(screen_copy);
        free(screen_wrapped);
        free(scrollback_scratch);
        reflow_snapshot_free(terminal, input, snapshot_count);
        return false;
    }
    TermCell blank = terminal_blank_like(terminal);
    for (size_t i = 0; i < capacity; i++) screen_copy[i] = blank;

    grid_clear_scrollback(terminal);
    /* reflow rewrites the scrollback linearly from slot zero; lines beyond
       the rewritten count keep stale content unless released here. the
       release covers every slot, not just the logical ring, so no cell
       reference can leak regardless of the previous layout. */
    for (uint16_t slot = 0; slot < terminal->scrollback_limit; slot++) {
        scrollback_line_release(terminal, slot);
    }

    uint32_t row = 0;
    while (row < input_count) {
        uint32_t first = row;
        uint32_t length = 0;
        bool continues;
        do {
            length += input[row].length;
            continues = input[row].wrapped != 0;
            row++;
        } while (continues && row < input_count);
        uint32_t positions = length == 0 ? 0 : reflow_unit_positions(input, first, row, columns);
        uint32_t output_rows = positions == 0 || columns == 0 ? 1u : (positions + columns - 1u) / columns;
        uint32_t unit_output_row = input[first].unit_output_row;
        uint32_t input_row = first;
        uint16_t input_column = 0;
        uint32_t positions_total = output_rows * columns;
        uint32_t position = 0;
        TermCell streamed;
        while (reflow_next_cell(input, row, &input_row, &input_column, &streamed)) {
            if (position >= positions_total) break;
            if (columns > 1 && (position % columns) == columns - 1u &&
                streamed.width == 2 && !streamed.continuation) {
                /* the wide pair may not straddle the wrap boundary: emit a
                   blank pad in the last column and defer the pair to the
                   next row */
                uint32_t pad_row = unit_output_row + position / columns;
                if (pad_row >= dropped_rows) {
                    reflow_write_cell(terminal, screen_copy, pad_row - dropped_rows,
                                      (uint16_t)(position % columns), blank,
                                      rows, columns, scrollback_rows, screen_start_row,
                                      screen_wrapped, position / columns + 1u < output_rows,
                                      scrollback_scratch);
                }
                position++;
            }
            TermCell cell = streamed;
            if (columns == 1 && (cell.width == 2 || cell.continuation)) {
                /* a width-1 terminal cannot represent wide pairs at all;
                   degrade both halves to padding so the cell model stays valid */
                cell = blank;
            }
            uint32_t output_row = unit_output_row + position / columns;
            if (output_row >= dropped_rows) {
                uint32_t relative_row = output_row - dropped_rows;
                uint16_t output_column = (uint16_t)(position % columns);
                bool row_wrapped = position / columns + 1u < output_rows;
                reflow_write_cell(terminal, screen_copy, relative_row, output_column, cell,
                                  rows, columns, scrollback_rows, screen_start_row,
                                  screen_wrapped, row_wrapped, scrollback_scratch);
            }
            position++;
        }
        while (position < positions_total) {
            uint32_t output_row = unit_output_row + position / columns;
            if (output_row >= dropped_rows) {
                uint32_t relative_row = output_row - dropped_rows;
                uint16_t output_column = (uint16_t)(position % columns);
                bool row_wrapped = position / columns + 1u < output_rows;
                reflow_write_cell(terminal, screen_copy, relative_row, output_column, blank,
                                  rows, columns, scrollback_rows, screen_start_row,
                                  screen_wrapped, row_wrapped, scrollback_scratch);
            }
            position++;
        }
    }

    terminal->scrollback_start = 0;
    terminal->scrollback_count = (uint16_t)scrollback_rows;
    for (size_t i = 0; i < capacity; i++) {
        terminal_cell_ref(terminal, screen_copy[i]);
    }
    for (size_t i = 0; i < capacity; i++) {
        terminal_cell_unref(terminal, terminal->normal_screen[i]);
    }
    memcpy(terminal->normal_screen, screen_copy, capacity * sizeof(TermCell));
    memcpy(terminal->normal_wrapped, screen_wrapped, (size_t)terminal->max_rows * sizeof(uint8_t));
    for (uint16_t i = 0; i < terminal->max_rows; i++) terminal->normal_order[i] = i;
    free(screen_copy);
    free(screen_wrapped);

    uint32_t unit_start = cursor_input_row;
    while (unit_start > 0 && input[unit_start - 1u].wrapped != 0) unit_start--;
    uint32_t offset = 0;
    for (uint32_t i = unit_start; i < cursor_input_row && i < input_count; i++) offset += input[i].length;
    if (cursor_input_row < input_count) {
        uint16_t width = input[cursor_input_row].width;
        uint16_t column = old_cursor.column < width ? old_cursor.column : (uint16_t)(width - 1u);
        offset += column;
    }
    uint32_t cursor_output_row = input[cursor_input_row < input_count ? cursor_input_row : 0].unit_output_row + offset / columns;
    uint16_t cursor_output_column = (uint16_t)(offset % columns);
    if (cursor_output_row < dropped_rows) {
        mapped_cursor->row = 0;
        mapped_cursor->column = 0;
    } else {
        uint32_t relative = cursor_output_row - dropped_rows;
        if (relative < scrollback_rows) {
            mapped_cursor->row = (uint16_t)(rows - 1u);
            mapped_cursor->column = (uint16_t)(columns - 1u);
        } else {
            uint32_t visible = relative - scrollback_rows;
            uint32_t screen_row = (uint32_t)screen_start_row + visible;
            mapped_cursor->row = screen_row >= rows ? (uint16_t)(rows - 1u) : (uint16_t)screen_row;
            mapped_cursor->column = cursor_output_column;
        }
    }

    free(scrollback_scratch);
    reflow_snapshot_free(terminal, input, snapshot_count);
    terminal->events |= TERM_EVENT_SCROLLBACK_CHANGED;
    return true;
}


static void shift_cursor_for_vertical_resize(TermCellPoint *cursor, uint16_t removed_top, uint16_t added_top)
{
    if (removed_top != 0) {
        cursor->row = cursor->row > removed_top ? (uint16_t)(cursor->row - removed_top) : 0;
    }
    if (added_top != 0) {
        cursor->row = (uint16_t)(cursor->row + added_top);
    }
}

static void clamp_cursor(TermTerminal *terminal, TermCellPoint *cursor)
{
    if (cursor->column >= terminal->columns) {
        cursor->column = (uint16_t)(terminal->columns - 1);
    }
    if (cursor->row >= terminal->rows) {
        cursor->row = (uint16_t)(terminal->rows - 1);
    }
}


/* Grow the backing store stride when a resize exceeds current allocation.
   Cells are moved wholesale (ownership transfers with the memory, so no
   reference counts change); rows/columns outside the old extent start as
   fresh zeroed cells exactly as in term_new. */
/* allocate and populate a grown screen without touching the live pointers.
   growth is commit-phase only after every allocation has succeeded, so a
   partial failure leaves the terminal fully consistent (the previous
   design freed-and-replaced one screen before allocating the other, so an
   OOM in the second left terminal->screen dangling into freed memory) */
static bool grow_one_screen_prepare(const TermCell *buffer, const uint16_t *order, const uint8_t *wrapped,
                                    uint16_t old_cols, uint16_t old_rows, uint16_t new_cols, uint16_t new_rows,
                                    TermCell **out_cells, uint16_t **out_order, uint8_t **out_wrapped)
{
    size_t new_count = (size_t)new_cols * new_rows;
    TermCell *cells = calloc(new_count, sizeof(TermCell));
    uint16_t *new_order = calloc(new_rows, sizeof(uint16_t));
    uint8_t *new_wrapped = calloc(new_rows, sizeof(uint8_t));
    if (cells == NULL || new_order == NULL || new_wrapped == NULL) {
        free(cells);
        free(new_order);
        free(new_wrapped);
        return false;
    }
    for (uint16_t row = 0; row < old_rows; row++) {
        uint16_t physical = order[row];
        for (uint16_t column = 0; column < old_cols; column++) {
            cells[(size_t)row * new_cols + column] = buffer[(size_t)physical * old_cols + column];
        }
        new_order[row] = row;
        new_wrapped[row] = wrapped[physical];
    }
    for (uint16_t row = old_rows; row < new_rows; row++) {
        new_order[row] = row;
    }
    *out_cells = cells;
    *out_order = new_order;
    *out_wrapped = new_wrapped;
    return true;
}

static bool grid_grow_backing_impl(TermTerminal *terminal, uint16_t columns, uint16_t rows)
{
    if (columns <= terminal->max_columns && rows <= terminal->max_rows) return true;
    uint16_t new_cols = columns > terminal->max_columns ? columns : terminal->max_columns;
    uint16_t new_rows = rows > terminal->max_rows ? rows : terminal->max_rows;
    uint16_t old_cols = terminal->max_columns;
    uint16_t old_rows = terminal->max_rows;

    TermCell *normal_cells = NULL, *alternate_cells = NULL;
    uint16_t *normal_order_new = NULL, *alternate_order_new = NULL;
    uint8_t *normal_wrapped_new = NULL, *alternate_wrapped_new = NULL;
    if (!grow_one_screen_prepare(terminal->normal_screen, terminal->normal_order, terminal->normal_wrapped,
                                 old_cols, old_rows, new_cols, new_rows,
                                 &normal_cells, &normal_order_new, &normal_wrapped_new)) return false;
    bool alternate_ok = terminal->alternate_screen == NULL ||
        grow_one_screen_prepare(terminal->alternate_screen, terminal->alternate_order, terminal->alternate_wrapped,
                                old_cols, old_rows, new_cols, new_rows,
                                &alternate_cells, &alternate_order_new, &alternate_wrapped_new);
    if (terminal->alternate_screen == NULL) {
        /* the order/wrapped arrays exist from term_new even while the cell
           buffer is lazily unallocated, and they must track max_rows just
           the same: terminal_ensure_alternate_screen later allocates the
           cells at the grown stride, so a stale short order array makes the
           very first alternate-screen write index out of bounds — the btop
           crash. grow them here even though there are no cells to move */
        alternate_ok = false;
        alternate_order_new = calloc(new_rows, sizeof(uint16_t));
        alternate_wrapped_new = calloc(new_rows, sizeof(uint8_t));
        if (alternate_order_new == NULL || alternate_wrapped_new == NULL) {
            free(alternate_order_new);
            free(alternate_wrapped_new);
            alternate_order_new = NULL;
            alternate_wrapped_new = NULL;
        } else {
            for (uint16_t row = 0; row < old_rows; row++) {
                alternate_order_new[row] = terminal->alternate_order[row];
                alternate_wrapped_new[row] = terminal->alternate_wrapped[row];
            }
            for (uint16_t row = old_rows; row < new_rows; row++) {
                alternate_order_new[row] = row;
            }
            alternate_ok = true;
        }
    }
    if (!alternate_ok) {
        free(normal_cells);
        free(normal_order_new);
        free(normal_wrapped_new);
        return false;
    }
    /* commit: every allocation succeeded, no failure exit past this point */
    free(terminal->normal_screen);
    free(terminal->normal_order);
    free(terminal->normal_wrapped);
    terminal->normal_screen = normal_cells;
    terminal->normal_order = normal_order_new;
    terminal->normal_wrapped = normal_wrapped_new;
    if (terminal->alternate_screen != NULL) {
        free(terminal->alternate_screen);
        terminal->alternate_screen = alternate_cells;
    }
    if (alternate_order_new != NULL) {
        free(terminal->alternate_order);
        free(terminal->alternate_wrapped);
        terminal->alternate_order = alternate_order_new;
        terminal->alternate_wrapped = alternate_wrapped_new;
    }
    /* scrollback lines are variable-length allocations independent of the
       stride: positions beyond a line's length read as blank, so widening
       the grid requires no scrollback migration at all */
    terminal->max_columns = new_cols;
    terminal->max_rows = new_rows;
    terminal->screen = terminal->active_screen == TERM_SCREEN_NORMAL ? terminal->normal_screen : terminal->alternate_screen;
    terminal->screen_order = terminal->active_screen == TERM_SCREEN_NORMAL ? terminal->normal_order : terminal->alternate_order;
    terminal->screen_wrapped = terminal->active_screen == TERM_SCREEN_NORMAL ? terminal->normal_wrapped : terminal->alternate_wrapped;
    return true;
}

bool term_resize(TermTerminal *terminal, uint16_t columns, uint16_t rows)
{
    if (terminal == NULL || columns == 0 || rows == 0 || columns > terminal->cap_columns || rows > terminal->cap_rows) {
        return false;
    }
    terminal->line_run.length = 0;
    if (!grid_grow_backing_impl(terminal, columns, rows)) {
        return false;
    }

    uint16_t old_rows = terminal->rows;
    uint16_t alternate_removed_top = rows < old_rows ? (uint16_t)(old_rows - rows) : 0;
    TermCellPoint mapped_normal_cursor = {0, 0};
    if (!reflow_normal_screen(terminal, columns, rows, &mapped_normal_cursor)) {
        return false;
    }
    if (terminal->alternate_screen != NULL) {
        resize_grid_storage(terminal, terminal->alternate_screen, terminal->alternate_order, terminal->alternate_wrapped,
                            columns, rows, alternate_removed_top, 0, 0);
    }

    if (terminal->active_screen == TERM_SCREEN_NORMAL) {
        terminal->cursor = mapped_normal_cursor;
    } else {
        terminal->normal_cursor = mapped_normal_cursor;
        shift_cursor_for_vertical_resize(&terminal->alternate_cursor, alternate_removed_top, 0);
        shift_cursor_for_vertical_resize(&terminal->cursor, alternate_removed_top, 0);
    }

    terminal->columns = columns;
    terminal->rows = rows;
    terminal->screen = terminal->active_screen == TERM_SCREEN_ALTERNATE ? terminal->alternate_screen : terminal->normal_screen;
    terminal->screen_order = terminal->active_screen == TERM_SCREEN_ALTERNATE ? terminal->alternate_order : terminal->normal_order;
    for (uint16_t row = 0; row < terminal->rows; row++) {
        grid_normalize_wide_row(terminal, row);
    }
    clamp_cursor(terminal, &terminal->cursor);
    clamp_cursor(terminal, &terminal->normal_cursor);
    clamp_cursor(terminal, &terminal->alternate_cursor);
    terminal->scroll_top = 0;
    terminal->scroll_bottom = (uint16_t)(rows - 1);
    terminal->left_margin = 0;
    terminal->right_margin = (uint16_t)(columns - 1);
    terminal->margin_options = 7;
    terminal->wrap_pending = false;
    terminal->events |= TERM_EVENT_SCREEN_CHANGED | TERM_EVENT_CURSOR_CHANGED;
    return true;
}

uint16_t term_columns(const TermTerminal *terminal)
{
    return terminal->columns;
}

uint16_t term_rows(const TermTerminal *terminal)
{
    return terminal->rows;
}

TermCellPoint term_cursor(const TermTerminal *terminal)
{
    return terminal->cursor;
}

bool term_wrap_pending(const TermTerminal *terminal)
{
    return terminal->wrap_pending;
}

const TermCell *term_cell_at(const TermTerminal *terminal, uint16_t row, uint16_t column)
{
    if (terminal == NULL || row >= terminal->rows || column >= terminal->columns) {
        return NULL;
    }
    return &terminal->screen[terminal_index(terminal, row, column)];
}

const char *term_cell_hyperlink(const TermTerminal *terminal, const TermCell *cell)
{
    if (terminal == NULL || cell == NULL || cell->hyperlink == 0 ||
        cell->hyperlink > TERM_HYPERLINK_POOL_SIZE) {
        return NULL;
    }
    const TermHyperlinkEntry *entry = &terminal->hyperlinks[cell->hyperlink - 1u];
    return entry->references == 0 ? NULL : entry->uri;
}

uint32_t term_take_events(TermTerminal *terminal)
{
    uint32_t events = terminal->events;
    terminal->events = TERM_EVENT_NONE;
    return events;
}

size_t term_take_output(TermTerminal *terminal, uint8_t *destination, size_t capacity)
{
    if (terminal == NULL || destination == NULL) {
        return 0;
    }
    size_t amount = terminal->output_length < capacity ? terminal->output_length : capacity;
    memcpy(destination, terminal->output, amount);
    memmove(terminal->output, terminal->output + amount, terminal->output_length - amount);
    terminal->output_length -= amount;
    return amount;
}

uint16_t term_scrollback_count(const TermTerminal *terminal)
{
    return terminal->scrollback_count;
}

static uint16_t param_or(const TermTerminal *terminal, unsigned index, uint16_t fallback);

static unsigned kitty_screen_index(const TermTerminal *terminal)
{
    return terminal->active_screen == TERM_SCREEN_ALTERNATE ? 1u : 0u;
}

unsigned term_kitty_keyboard_flags(const TermTerminal *terminal)
{
    if (terminal == NULL) return 0;
    return terminal->kitty_keyboard_flags[kitty_screen_index(terminal)];
}

static void kitty_keyboard_control(TermTerminal *terminal)
{
    unsigned screen = kitty_screen_index(terminal);
    uint8_t marker = terminal->parser.private_marker;
    unsigned flags = param_or(terminal, 0, 0);
    if (marker == '>') {
        uint8_t count = terminal->kitty_keyboard_stack_count[screen];
        if (count == TERM_KITTY_KEYBOARD_STACK_SIZE) {
            memmove(terminal->kitty_keyboard_stack[screen],
                    terminal->kitty_keyboard_stack[screen] + 1,
                    TERM_KITTY_KEYBOARD_STACK_SIZE - 1u);
            count--;
        }
        terminal->kitty_keyboard_stack[screen][count++] = terminal->kitty_keyboard_flags[screen];
        terminal->kitty_keyboard_stack_count[screen] = count;
        terminal->kitty_keyboard_flags[screen] = (uint8_t)(flags & 31u);
    } else if (marker == '<') {
        unsigned amount = terminal->parser.param_count == 0 ? 1u : flags;
        while (amount-- != 0 && terminal->kitty_keyboard_stack_count[screen] != 0) {
            uint8_t count = (uint8_t)(terminal->kitty_keyboard_stack_count[screen] - 1u);
            terminal->kitty_keyboard_flags[screen] = terminal->kitty_keyboard_stack[screen][count];
            terminal->kitty_keyboard_stack_count[screen] = count;
        }
    } else if (marker == '=') {
        unsigned mode = param_or(terminal, 1, 1);
        if (mode == 1) terminal->kitty_keyboard_flags[screen] = (uint8_t)(flags & 31u);
        else if (mode == 2) terminal->kitty_keyboard_flags[screen] |= (uint8_t)(flags & 31u);
        else if (mode == 3) terminal->kitty_keyboard_flags[screen] &= (uint8_t)~(flags & 31u);
    } else if (marker == '?') {
        char response[32];
        int length = snprintf(response, sizeof(response), "\x1b[?%uu",
                              (unsigned)terminal->kitty_keyboard_flags[screen]);
        if (length > 0 && (size_t)length < sizeof(response)) terminal_queue_output(terminal, response);
    }
}

void term_set_color_scheme_dark(TermTerminal *terminal, bool dark)
{
    if (terminal == NULL) return;
    bool changed = terminal->color_scheme_dark != dark;
    terminal->color_scheme_dark = dark;
    if (changed && (terminal->modes & TERM_MODE_COLOR_SCHEME_NOTIFICATIONS) != 0) {
        terminal_queue_output(terminal, dark ? "\x1b[?997;1n" : "\x1b[?997;2n");
    }
}

uint32_t term_scrollback_epoch(const TermTerminal *terminal)
{
    return terminal == NULL ? 0u : terminal->scrollback_epoch;
}


static uint32_t terminal_logical_cursor_row(const TermTerminal *terminal)
{
    return term_scrollback_count(terminal) + terminal->cursor.row;
}

static TermCommandRecord *terminal_append_command_record(TermTerminal *terminal)
{
    unsigned position;
    if (terminal->command_record_count == 64u) {
        position = terminal->command_record_start;
        terminal->command_record_start = (uint8_t)((terminal->command_record_start + 1u) % 64u);
    } else {
        position = (unsigned)((terminal->command_record_start + terminal->command_record_count) % 64u);
        terminal->command_record_count++;
    }
    TermCommandRecord *record = &terminal->command_records[position];
    memset(record, 0, sizeof(*record));
    record->prompt_row = terminal_logical_cursor_row(terminal);
    return record;
}

static TermCommandRecord *terminal_latest_command_record(TermTerminal *terminal, bool create)
{
    if (terminal->command_record_count == 0) {
        return create ? terminal_append_command_record(terminal) : NULL;
    }
    unsigned position = (unsigned)((terminal->command_record_start + terminal->command_record_count - 1u) % 64u);
    return &terminal->command_records[position];
}

bool term_last_command_output_range(const TermTerminal *terminal, uint32_t *start_row, uint32_t *end_row)
{
    if (terminal == NULL || start_row == NULL || end_row == NULL) return false;
    for (uint8_t reverse = 0; reverse < terminal->command_record_count; reverse++) {
        unsigned position = (unsigned)((terminal->command_record_start + terminal->command_record_count - 1u + 64u - reverse) % 64u);
        const TermCommandRecord *record = &terminal->command_records[position];
        if ((record->valid_mask & (TERM_COMMAND_OUTPUT_VALID | TERM_COMMAND_FINISH_VALID)) ==
            (TERM_COMMAND_OUTPUT_VALID | TERM_COMMAND_FINISH_VALID) && record->finish_row >= record->output_row) {
            *start_row = record->output_row;
            *end_row = record->finish_row;
            return true;
        }
    }
    return false;
}

uint16_t term_prompt_mark_count(const TermTerminal *terminal)
{
    return terminal == NULL ? 0u : terminal->prompt_mark_count;
}

uint32_t term_prompt_mark(const TermTerminal *terminal, uint16_t index)
{
    if (terminal == NULL || index >= terminal->prompt_mark_count) return 0;
    return terminal->prompt_marks[index];
}

const TermCell *terminal_history_span(const TermTerminal *terminal, uint16_t line, uint16_t *length)
{
    *length = 0;
    if (terminal == NULL || line >= terminal->scrollback_count) return NULL;
    uint16_t slot = (uint16_t)((terminal->scrollback_start + line) % terminal->scrollback_limit);
    *length = terminal->scrollback_length[slot];
    return terminal->scrollback[slot] != NULL ? terminal->scrollback[slot]->cells : NULL;
}

const TermCell *term_scrollback_cell_at(const TermTerminal *terminal, uint16_t line_index, uint16_t column)
{
    if (terminal == NULL || line_index >= terminal->scrollback_count || column >= terminal->max_columns) {
        return NULL;
    }
    uint16_t length;
    const TermCell *cells = terminal_history_span(terminal, line_index, &length);
    /* positions beyond a line's significant length are blank padding: report
       the canonical blank instead of storing padding cells. the static is
       safe because terminal use is single-threaded. */
    if (column >= length || cells == NULL) {
        static TermCell padding_blank;
        static const TermTerminal *padding_owner;
        if (padding_owner != terminal) {
            padding_blank = terminal_blank_like(terminal);
            /* padding was never written: it renders in the terminal's default
               colors regardless of the pen state at the time of asking */
            padding_blank.foreground = 0;  /* color slot zero encodes the default */
            padding_blank.background = 0;
            padding_blank.attrs = 0;
            padding_owner = terminal;
        }
        return &padding_blank;
    }
    return &cells[column];
}

const TermCell *term_view_cell_at(const TermTerminal *terminal, uint16_t row, uint16_t column, uint16_t scroll_offset)
{
    if (terminal == NULL || row >= terminal->rows || column >= terminal->columns ||
        scroll_offset > terminal->scrollback_count) {
        return NULL;
    }
    int32_t total_lines = (int32_t)terminal->scrollback_count + terminal->rows;
    int32_t source = total_lines - terminal->rows - scroll_offset + row;
    if (source < 0) {
        return NULL;
    }
    if (source < terminal->scrollback_count) {
        return term_scrollback_cell_at(terminal, (uint16_t)source, column);
    }
    return term_cell_at(terminal, (uint16_t)(source - terminal->scrollback_count), column);
}

size_t term_line_copy_text(const TermTerminal *terminal, uint32_t line_index,
                           uint8_t *destination, size_t capacity)
{
    if (terminal == NULL) {
        return 0;
    }
    uint32_t total = (uint32_t)terminal->scrollback_count + terminal->rows;
    if (line_index >= total) {
        return 0;
    }
    bool in_scrollback = line_index < terminal->scrollback_count;
    uint16_t row = in_scrollback ? (uint16_t)line_index : (uint16_t)(line_index - terminal->scrollback_count);

    uint16_t used_last = 0;
    bool any = false;
    for (uint16_t column = 0; column < terminal->columns; column++) {
        const TermCell *cell = in_scrollback
            ? term_scrollback_cell_at(terminal, row, column)
            : term_cell_at(terminal, row, column);
        if (cell == NULL || cell->continuation) {
            continue;
        }
        if (cell->scalar != ' ' && cell->scalar != 0) {
            used_last = column;
            any = true;
        }
    }

    size_t required = 0;
    if (any) {
        for (uint16_t column = 0; column <= used_last; column++) {
            const TermCell *cell = in_scrollback
                ? term_scrollback_cell_at(terminal, row, column)
                : term_cell_at(terminal, row, column);
            if (cell == NULL || cell->continuation) {
                continue;
            }
            uint32_t scalars[TERM_COMPOSED_MAX_SCALARS];
            size_t scalar_count = term_cell_grapheme(terminal, cell, scalars, TERM_COMPOSED_MAX_SCALARS);
            for (size_t scalar_index = 0; scalar_index < scalar_count; scalar_index++) {
                uint8_t encoded[4];
                size_t length = term_utf8_encode(scalars[scalar_index], encoded);
                if (destination != NULL && required + length < capacity) {
                    memcpy(destination + required, encoded, length);
                }
                required += length;
            }
            if (column == UINT16_MAX) break;
        }
    }
    if (destination != NULL && capacity != 0) {
        destination[required < capacity ? required : capacity - 1] = '\0';
    }
    return required;
}


static void normalize_selection(uint16_t *start_row, uint16_t *start_column, uint16_t *end_row, uint16_t *end_column)
{
    if (*start_row > *end_row || (*start_row == *end_row && *start_column > *end_column)) {
        uint16_t row = *start_row;
        uint16_t column = *start_column;
        *start_row = *end_row;
        *start_column = *end_column;
        *end_row = row;
        *end_column = column;
    }
}


static const TermCell *logical_cell_at(const TermTerminal *terminal, uint32_t line_index, uint16_t column)
{
    if (column >= terminal->columns) {
        return NULL;
    }
    if (line_index < terminal->scrollback_count) {
        return term_scrollback_cell_at(terminal, (uint16_t)line_index, column);
    }
    uint32_t row = line_index - terminal->scrollback_count;
    if (row >= terminal->rows) {
        return NULL;
    }
    return term_cell_at(terminal, (uint16_t)row, column);
}

static bool logical_line_wrapped(const TermTerminal *terminal, uint32_t line_index)
{
    if (line_index < terminal->scrollback_count) {
        uint16_t slot = (uint16_t)((terminal->scrollback_start + line_index) % terminal->scrollback_limit);
        return terminal->scrollback_wrapped[slot] != 0;
    }
    uint32_t row = line_index - terminal->scrollback_count;
    if (row >= terminal->rows) return false;
    return terminal->screen_wrapped[terminal->screen_order[row]] != 0;
}

static bool view_line_wrapped(const TermTerminal *terminal, uint16_t row, uint16_t scroll_offset)
{
    int32_t total_lines = (int32_t)terminal->scrollback_count + terminal->rows;
    int32_t source = total_lines - terminal->rows - scroll_offset + row;
    if (source < 0) return false;
    return logical_line_wrapped(terminal, (uint32_t)source);
}

static void normalize_logical_selection(uint32_t *start_row, uint16_t *start_column,
                                        uint32_t *end_row, uint16_t *end_column)
{
    if (*start_row > *end_row || (*start_row == *end_row && *start_column > *end_column)) {
        uint32_t row = *start_row;
        uint16_t column = *start_column;
        *start_row = *end_row;
        *start_column = *end_column;
        *end_row = row;
        *end_column = column;
    }
}

bool term_logical_row_wrapped(const TermTerminal *terminal, uint32_t row)
{
    return terminal != NULL && logical_line_wrapped(terminal, row);
}

size_t term_logical_copy_rectangular(const TermTerminal *terminal,
                                     uint32_t top_row, uint16_t left_column,
                                     uint32_t bottom_row, uint16_t right_column,
                                     uint8_t *destination, size_t capacity)
{
    if (terminal == NULL || left_column >= terminal->columns || right_column >= terminal->columns) {
        return 0;
    }
    uint32_t total = (uint32_t)terminal->scrollback_count + terminal->rows;
    if (top_row >= total || bottom_row >= total) {
        return 0;
    }
    if (top_row > bottom_row) {
        uint32_t swap = top_row;
        top_row = bottom_row;
        bottom_row = swap;
    }
    if (left_column > right_column) {
        uint16_t swap = left_column;
        left_column = right_column;
        right_column = swap;
    }
    size_t required = 0;
    for (uint32_t row = top_row; row <= bottom_row; row++) {
        uint16_t used_last = left_column;
        bool any = false;
        for (uint16_t column = left_column; column <= right_column; column++) {
            const TermCell *cell = logical_cell_at(terminal, row, column);
            if (cell == NULL || cell->continuation) {
                if (column == UINT16_MAX) break;
                continue;
            }
            if (cell->scalar != ' ' && cell->scalar != 0) {
                used_last = column;
                any = true;
            }
            if (column == UINT16_MAX) break;
        }
        for (uint16_t column = left_column; any && column <= right_column && column <= used_last; column++) {
            const TermCell *cell = logical_cell_at(terminal, row, column);
            if (cell == NULL || cell->continuation) {
                if (column == UINT16_MAX) break;
                continue;
            }
            uint32_t scalars[TERM_COMPOSED_MAX_SCALARS];
            size_t scalar_count = term_cell_grapheme(terminal, cell, scalars, TERM_COMPOSED_MAX_SCALARS);
            for (size_t scalar_index = 0; scalar_index < scalar_count; scalar_index++) {
                uint8_t encoded[4];
                size_t length = term_utf8_encode(scalars[scalar_index], encoded);
                if (destination != NULL && required + length < capacity) {
                    memcpy(destination + required, encoded, length);
                }
                required += length;
            }
            if (column == UINT16_MAX) break;
        }
        if (row != bottom_row) {
            if (destination != NULL && required < capacity) {
                destination[required] = '\n';
            }
            required += 1u;
        }
    }
    if (destination != NULL && required < capacity) {
        destination[required] = '\0';
    }
    return required;
}

size_t term_logical_copy_text(const TermTerminal *terminal,
                              uint32_t start_row, uint16_t start_column,
                              uint32_t end_row, uint16_t end_column,
                              uint8_t *destination, size_t capacity)
{
    if (terminal == NULL || start_column >= terminal->columns || end_column >= terminal->columns) {
        return 0;
    }
    uint32_t total = (uint32_t)terminal->scrollback_count + terminal->rows;
    if (start_row >= total || end_row >= total) {
        return 0;
    }
    normalize_logical_selection(&start_row, &start_column, &end_row, &end_column);

    size_t required = 0;
    for (uint32_t row = start_row; row <= end_row; row++) {
        uint16_t first = row == start_row ? start_column : 0;
        uint16_t last = row == end_row ? end_column : (uint16_t)(terminal->columns - 1);
        uint16_t used_last = first;
        bool any = false;
        for (uint16_t column = first; column <= last; column++) {
            const TermCell *cell = logical_cell_at(terminal, row, column);
            if (cell == NULL || cell->continuation) {
                if (column == UINT16_MAX) break;
                continue;
            }
            if (cell->scalar != ' ' && cell->scalar != 0) {
                used_last = column;
                any = true;
            }
            if (column == UINT16_MAX) break;
        }
        for (uint16_t column = first; any && column <= last && column <= used_last; column++) {
            const TermCell *cell = logical_cell_at(terminal, row, column);
            if (cell == NULL || cell->continuation) {
                if (column == UINT16_MAX) break;
                continue;
            }
            uint32_t scalars[TERM_COMPOSED_MAX_SCALARS];
            size_t scalar_count = term_cell_grapheme(terminal, cell, scalars, TERM_COMPOSED_MAX_SCALARS);
            for (size_t scalar_index = 0; scalar_index < scalar_count; scalar_index++) {
                uint8_t encoded[4];
                size_t length = term_utf8_encode(scalars[scalar_index], encoded);
                if (destination != NULL && required + length < capacity) {
                    memcpy(destination + required, encoded, length);
                }
                required += length;
            }
            if (column == UINT16_MAX) break;
        }
        if (row != end_row && !logical_line_wrapped(terminal, row)) {
            if (destination != NULL && required + 1 < capacity) {
                destination[required] = '\n';
            }
            required++;
        }
        if (row == UINT32_MAX) break;
    }
    if (destination != NULL && capacity != 0) {
        destination[required < capacity ? required : capacity - 1] = '\0';
    }
    return required;
}

size_t term_view_copy_text(const TermTerminal *terminal, uint16_t scroll_offset,
                           uint16_t start_row, uint16_t start_column,
                           uint16_t end_row, uint16_t end_column,
                           uint8_t *destination, size_t capacity)
{
    if (terminal == NULL || start_row >= terminal->rows || end_row >= terminal->rows ||
        start_column >= terminal->columns || end_column >= terminal->columns) {
        return 0;
    }
    normalize_selection(&start_row, &start_column, &end_row, &end_column);

    size_t required = 0;
    for (uint16_t row = start_row; row <= end_row; row++) {
        uint16_t first = row == start_row ? start_column : 0;
        uint16_t last = row == end_row ? end_column : (uint16_t)(terminal->columns - 1);
        uint16_t used_last = first;
        bool any = false;

        for (uint16_t column = first; column <= last; column++) {
            const TermCell *cell = term_view_cell_at(terminal, row, column, scroll_offset);
            if (cell == NULL || cell->continuation) {
                if (column == UINT16_MAX) break;
                continue;
            }
            if (cell->scalar != ' ' && cell->scalar != 0) {
                used_last = column;
                any = true;
            }
            if (column == UINT16_MAX) break;
        }

        for (uint16_t column = first; any && column <= last && column <= used_last; column++) {
            const TermCell *cell = term_view_cell_at(terminal, row, column, scroll_offset);
            if (cell == NULL || cell->continuation) {
                if (column == UINT16_MAX) break;
                continue;
            }
            uint32_t scalars[TERM_COMPOSED_MAX_SCALARS];
            size_t scalar_count = term_cell_grapheme(terminal, cell, scalars, TERM_COMPOSED_MAX_SCALARS);
            for (size_t scalar_index = 0; scalar_index < scalar_count; scalar_index++) {
                uint8_t encoded[4];
                size_t length = term_utf8_encode(scalars[scalar_index], encoded);
                if (destination != NULL && required + length < capacity) {
                    memcpy(destination + required, encoded, length);
                }
                required += length;
            }
            if (column == UINT16_MAX) break;
        }
        if (row != end_row && !view_line_wrapped(terminal, row, scroll_offset)) {
            if (destination != NULL && required + 1 < capacity) {
                destination[required] = '\n';
            }
            required++;
        }
        if (row == UINT16_MAX) break;
    }

    if (destination != NULL && capacity != 0) {
        destination[required < capacity ? required : capacity - 1] = '\0';
    }
    return required;
}

TermMode term_modes(const TermTerminal *terminal)
{
    return terminal == NULL ? 0u : terminal->modes;
}

bool term_synchronized_output(const TermTerminal *terminal)
{
    return terminal != NULL && (terminal->modes & TERM_MODE_SYNCHRONIZED_OUTPUT) != 0;
}

static bool valid_key_category(unsigned category)
{
    return category < 8u && category != 5u;
}

static int default_modify_key_mode(unsigned category)
{
    return category == 1u || category == 2u ? 2 : 0;
}

static void reset_key_modifier_state(TermTerminal *terminal)
{
    for (unsigned category = 0; category < 8u; category++) {
        terminal->modify_key_modes[category] = (int8_t)default_modify_key_mode(category);
        terminal->modify_key_ignore[category] = 0;
        terminal->format_key_modes[category] = 0;
    }
}

int term_modify_key_mode(const TermTerminal *terminal, unsigned category)
{
    return terminal == NULL || !valid_key_category(category) ? 0 : terminal->modify_key_modes[category];
}

unsigned term_modify_key_ignore(const TermTerminal *terminal, unsigned category)
{
    return terminal == NULL || !valid_key_category(category) ? 0u : terminal->modify_key_ignore[category];
}

unsigned term_format_key_mode(const TermTerminal *terminal, unsigned category)
{
    return terminal == NULL || !valid_key_category(category) ? 0u : terminal->format_key_modes[category];
}

unsigned term_modify_other_keys(const TermTerminal *terminal)
{
    /* the internal mode can be -1 (CSI >4n disables the category); the
       unsigned accessor must not leak that sentinel — callers compare
       against 1/2/3 and UINT_MAX would spuriously enable encoding of
       even unmodified keys. disabled means 0 to the outside */
    int mode = term_modify_key_mode(terminal, 4u);
    return mode < 0 ? 0u : (unsigned)mode;
}

unsigned term_modify_other_keys_ignore(const TermTerminal *terminal)
{
    return term_modify_key_ignore(terminal, 4u);
}

unsigned term_format_other_keys(const TermTerminal *terminal)
{
    return term_format_key_mode(terminal, 4u);
}

TermScreen term_screen(const TermTerminal *terminal)
{
    return terminal == NULL ? TERM_SCREEN_NORMAL : terminal->active_screen;
}

TermCursorStyle term_cursor_style(const TermTerminal *terminal)
{
    return terminal == NULL ? TERM_CURSOR_BLOCK : terminal->cursor_style;
}

bool term_cursor_blink(const TermTerminal *terminal)
{
    if (terminal == NULL) return true;
    return terminal->cursor_blink && (terminal->modes & TERM_MODE_CURSOR_BLINK_CONTROL) != 0;
}

const char *term_title(const TermTerminal *terminal)
{
    return terminal == NULL ? "" : terminal->title;
}

void term_set_initial_colors(TermTerminal *terminal, const uint8_t foreground[3], const uint8_t background[3],
                             const uint8_t (*palette16)[3])
{
    if (terminal == NULL) return;
    if (foreground != NULL) {
        memcpy(terminal->base_foreground_rgb, foreground, 3);
        memcpy(terminal->base_cursor_rgb, foreground, 3);
        if (!terminal->foreground_modified) {
            memcpy(terminal->foreground_rgb, foreground, 3);
        }
        if (!terminal->cursor_modified) {
            memcpy(terminal->cursor_rgb, foreground, 3);
        }
    }
    if (background != NULL) {
        memcpy(terminal->base_background_rgb, background, 3);
        if (!terminal->background_modified) {
            memcpy(terminal->background_rgb, background, 3);
        }
    }
    if (palette16 != NULL) {
        memcpy(terminal->base_palette, palette16, 16u * 3u);
        for (unsigned index = 0; index < 16u; index++) {
            if ((terminal->palette_modified[index / 32u] & (1u << (index % 32u))) != 0) continue;
            memcpy(terminal->palette[index], palette16[index], 3);
        }
    }
}

void term_copy_palette(const TermTerminal *terminal, uint8_t (*palette)[3])
{
    if (terminal == NULL || palette == NULL) return;
    memcpy(palette, terminal->palette, sizeof(terminal->palette));
}

void term_default_color_rgb(const TermTerminal *terminal, bool foreground, uint8_t rgb[3])
{
    if (terminal == NULL || rgb == NULL) return;
    memcpy(rgb, foreground ? terminal->foreground_rgb : terminal->background_rgb, 3);
}

void term_cursor_color_rgb(const TermTerminal *terminal, uint8_t rgb[3])
{
    if (terminal == NULL || rgb == NULL) return;
    memcpy(rgb, terminal->cursor_rgb, 3);
}

bool term_validate_invariants(const TermTerminal *terminal)
{
    if (terminal == NULL || terminal->columns == 0 || terminal->rows == 0 ||
        terminal->columns > terminal->max_columns || terminal->rows > terminal->max_rows ||
        terminal->cursor.column >= terminal->columns || terminal->cursor.row >= terminal->rows ||
        terminal->scroll_top > terminal->scroll_bottom || terminal->scroll_bottom >= terminal->rows ||
        terminal->left_margin > terminal->right_margin || terminal->right_margin >= terminal->columns ||
        terminal->output_length > TERM_OUTPUT_CAPACITY) {
        return false;
    }

    uint32_t observed[TERM_COMPOSED_POOL_SIZE] = {0};
    uint32_t observed_links[TERM_HYPERLINK_POOL_SIZE] = {0};
    size_t screen_capacity = (size_t)terminal->max_columns * terminal->max_rows;
    for (size_t i = 0; i < screen_capacity; i++) {
        TermScalar scalar = terminal->normal_screen[i].scalar;
        if (scalar >= TERM_COMPOSED_BASE && scalar < TERM_COMPOSED_BASE + TERM_COMPOSED_POOL_SIZE) observed[scalar - TERM_COMPOSED_BASE]++;
        scalar = terminal->alternate_screen != NULL ? terminal->alternate_screen[i].scalar : 0;
        if (scalar >= TERM_COMPOSED_BASE && scalar < TERM_COMPOSED_BASE + TERM_COMPOSED_POOL_SIZE) observed[scalar - TERM_COMPOSED_BASE]++;
        uint16_t link = terminal->normal_screen[i].hyperlink;
        if (link != 0 && link <= TERM_HYPERLINK_POOL_SIZE) observed_links[link - 1u]++;
        link = terminal->alternate_screen != NULL ? terminal->alternate_screen[i].hyperlink : 0;
        if (link != 0 && link <= TERM_HYPERLINK_POOL_SIZE) observed_links[link - 1u]++;
    }
    for (uint16_t slot = 0; slot < terminal->scrollback_limit; slot++) {
        const TermHistoryLine *entry = terminal->scrollback[slot];
        uint16_t width = terminal->scrollback_length[slot];
        if ((entry == NULL) != (width == 0)) return false;
        if (entry == NULL) continue;
        if (entry->owners == 0 || entry->owners > terminal->scrollback_count ||
            width > entry->capacity || entry->capacity > 2u * width) return false;
        const TermCell *line = entry->cells;
        for (uint16_t column = 0; column < width; column++) {
            TermScalar scalar = line[column].scalar;
            if (scalar >= TERM_COMPOSED_BASE && scalar < TERM_COMPOSED_BASE + TERM_COMPOSED_POOL_SIZE) observed[scalar - TERM_COMPOSED_BASE]++;
            uint16_t link = line[column].hyperlink;
            if (link != 0 && link <= TERM_HYPERLINK_POOL_SIZE) observed_links[link - 1u]++;
        }
    }
    if (terminal->pen.hyperlink != 0 && terminal->pen.hyperlink <= TERM_HYPERLINK_POOL_SIZE) {
        observed_links[terminal->pen.hyperlink - 1u]++;
    }
    for (size_t i = 0; i < TERM_COMPOSED_POOL_SIZE; i++) {
        if (terminal->graphemes[i].references != observed[i]) {
            return false;
        }
    }

    uint8_t free_seen[TERM_COMPOSED_POOL_SIZE] = {0};
    if (terminal->grapheme_free_count > TERM_COMPOSED_POOL_SIZE) {
        return false;
    }
    for (uint16_t i = 0; i < terminal->grapheme_free_count; i++) {
        uint16_t index = terminal->grapheme_free[i];
        if (index >= TERM_COMPOSED_POOL_SIZE || free_seen[index] != 0) {
            return false;
        }
        free_seen[index] = 1;
    }
    uint8_t hash_seen[TERM_COMPOSED_POOL_SIZE] = {0};
    for (uint32_t bucket = 0; bucket < TERM_COMPOSED_HASH_SIZE; bucket++) {
        unsigned chain_length = 0;
        for (uint16_t id = terminal->grapheme_hash_buckets[bucket]; id != 0;
             id = terminal->graphemes[id - 1u].hash_next) {
            if (id > TERM_COMPOSED_POOL_SIZE || ++chain_length > TERM_COMPOSED_POOL_SIZE) {
                return false;
            }
            uint16_t index = (uint16_t)(id - 1u);
            const TermGraphemeEntry *entry = &terminal->graphemes[index];
            if (hash_seen[index] != 0 || entry->references == 0 ||
                terminal_grapheme_hash(entry->scalars, entry->length) != bucket) {
                return false;
            }
            hash_seen[index] = 1;
        }
    }
    for (size_t i = 0; i < TERM_COMPOSED_POOL_SIZE; i++) {
        bool active = terminal->graphemes[i].references != 0;
        if (active && hash_seen[i] == 0) return false;
        if (!active && hash_seen[i] != 0) return false;
        if (!active && free_seen[i] == 0) return false;
        if (active && free_seen[i] != 0) return false;
    }
    uint16_t live_links = 0;
    for (size_t i = 0; i < TERM_HYPERLINK_POOL_SIZE; i++) {
        if (observed_links[i] != 0) live_links++;
        if (terminal->hyperlinks[i].references != observed_links[i]) {
            return false;
        }
    }
    if (live_links != terminal->live_links) return false;

    for (uint16_t row = 0; row < terminal->rows; row++) {
        for (uint16_t column = 0; column < terminal->columns; column++) {
            const TermCell *cell = &terminal->screen[terminal_index(terminal, row, column)];
            if (cell->width > 2 || (cell->continuation && cell->width != 0)) {
                return false;
            }
            if (cell->continuation) {
                if (column == 0) {
                    return false;
                }
                const TermCell *left = &terminal->screen[terminal_index(terminal, row, (uint16_t)(column - 1))];
                if (left->width != 2 || left->continuation) {
                    return false;
                }
            }
            if (cell->width == 2) {
                if (column + 1 >= terminal->columns) {
                    return false;
                }
                const TermCell *right = &terminal->screen[terminal_index(terminal, row, (uint16_t)(column + 1))];
                if (!right->continuation) {
                    return false;
                }
            }
        }
    }
    return true;
}

void terminal_queue_output(TermTerminal *terminal, const char *bytes)
{
    size_t length = strlen(bytes);
    if (length > TERM_OUTPUT_CAPACITY - terminal->output_length) {
        terminal->events |= TERM_EVENT_OUTPUT_OVERFLOW;
        return;
    }
    memcpy(terminal->output + terminal->output_length, bytes, length);
    terminal->output_length += length;
}

bool terminal_tab_stop_get(const TermTerminal *terminal, uint16_t column)
{
    if (column >= 1024u) {
        return false;
    }
    return (terminal->tab_stops[column / 8u] & (uint8_t)(1u << (column % 8u))) != 0;
}

void terminal_tab_stop_set(TermTerminal *terminal, uint16_t column, bool enabled)
{
    if (column >= 1024u) {
        return;
    }
    uint8_t mask = (uint8_t)(1u << (column % 8u));
    if (enabled) terminal->tab_stops[column / 8u] |= mask;
    else terminal->tab_stops[column / 8u] &= (uint8_t)~mask;
}

static uint8_t grapheme_width(const TermTerminal *terminal, const uint32_t *scalars, size_t length)
{
    int width = 0;
    for (size_t i = 0; i < length; i++) {
        int scalar_width = terminal_scalar_width(terminal, scalars[i]);
        if (scalar_width > width) {
            width = scalar_width;
        }
    }
    bool regional_pair = false;
    bool keycap = false;
    unsigned regional_count = 0;
    for (size_t i = 0; i < length; i++) {
        if (scalars[i] >= 0x1f1e6u && scalars[i] <= 0x1f1ffu) regional_count++;
        if (scalars[i] == 0x20e3u) keycap = true;
    }
    regional_pair = regional_count >= 2;
    if (regional_pair || keycap) width = 2;
    if (width < 1) width = 1;
    if (width > 2) width = 2;
    return (uint8_t)width;
}

uint32_t terminal_compose_scalars(TermTerminal *terminal, const uint32_t *scalars, size_t length)
{
    if (length == 0) {
        return UINT32_MAX;
    }
    if (length == 1) {
        return scalars[0];
    }
    if (length > TERM_COMPOSED_MAX_SCALARS) {
        return UINT32_MAX;
    }

    uint32_t bucket = terminal_grapheme_hash(scalars, length);
    for (uint16_t id = terminal->grapheme_hash_buckets[bucket]; id != 0;
         id = terminal->graphemes[id - 1u].hash_next) {
        TermGraphemeEntry *entry = &terminal->graphemes[id - 1u];
        if (entry->length == length &&
            memcmp(entry->scalars, scalars, length * sizeof(uint32_t)) == 0) {
            return TERM_COMPOSED_BASE + (uint32_t)(id - 1u);
        }
    }
    if (terminal->grapheme_free_count == 0) {
        return UINT32_MAX;
    }

    uint16_t index = terminal->grapheme_free[--terminal->grapheme_free_count];
    TermGraphemeEntry *entry = &terminal->graphemes[index];
    memcpy(entry->scalars, scalars, length * sizeof(uint32_t));
    entry->length = (uint8_t)length;
    entry->width = grapheme_width(terminal, scalars, length);
    entry->references = 0;
    terminal_grapheme_hash_insert(terminal, index);
    return TERM_COMPOSED_BASE + (uint32_t)index;
}

size_t term_cell_grapheme(const TermTerminal *terminal, const TermCell *cell, uint32_t *scalars_out, size_t capacity)
{
    if (terminal == NULL || cell == NULL) {
        return 0;
    }
    if (terminal_composed_scalar(cell->scalar)) {
        const TermGraphemeEntry *entry = &terminal->graphemes[cell->scalar - TERM_COMPOSED_BASE];
        if (entry->references == 0) {
            return 0;
        }
        if (scalars_out != NULL) {
            size_t amount = entry->length < capacity ? entry->length : capacity;
            memcpy(scalars_out, entry->scalars, amount * sizeof(uint32_t));
        }
        return entry->length;
    }
    if (scalars_out != NULL && capacity != 0) {
        scalars_out[0] = cell->scalar;
    }
    return 1;
}

void terminal_break_grapheme(TermTerminal *terminal)
{
    terminal->parser.grapheme_state = 0;
    terminal->parser.grapheme_last = 0;
    terminal->parser.grapheme_have_last = false;
    terminal->parser.last_glyph_valid = false;
}

static void tab_stops_reset(TermTerminal *terminal)
{
    memset(terminal->tab_stops, 0, sizeof(terminal->tab_stops));
    for (uint16_t column = 8; column < terminal->max_columns; column = (uint16_t)(column + 8u)) {
        terminal_tab_stop_set(terminal, column, true);
    }
}

void terminal_save_cursor(TermTerminal *terminal)
{
    TermSavedCursor *saved = terminal->active_screen == TERM_SCREEN_ALTERNATE
        ? &terminal->saved_alternate
        : &terminal->saved_normal;
    saved->valid = true;
    saved->cursor = terminal->cursor;
    saved->wrap_pending = terminal->wrap_pending;
    saved->origin_mode = (terminal->modes & TERM_MODE_ORIGIN) != 0;
    saved->gl_charset = terminal->gl_charset;
    saved->single_shift = terminal->single_shift;
    memcpy(saved->gsets, terminal->gsets, sizeof(saved->gsets));
    saved->attrs = terminal->pen.attrs;
    saved->foreground = terminal->pen.foreground;
    saved->background = terminal->pen.background;
}

void terminal_restore_cursor(TermTerminal *terminal)
{
    const TermSavedCursor *saved = terminal->active_screen == TERM_SCREEN_ALTERNATE
        ? &terminal->saved_alternate
        : &terminal->saved_normal;
    if (!saved->valid) {
        terminal->cursor = (TermCellPoint){0, 0};
        terminal->wrap_pending = false;
        terminal->modes &= ~TERM_MODE_ORIGIN;
        terminal->pen.attrs = TERM_ATTR_NONE;
        terminal->pen.foreground = 0;
        terminal->pen.background = 0;
        for (unsigned set = 0; set < 4u; set++) terminal->gsets[set] = 'B';
        terminal->gl_charset = 0;
        terminal->single_shift = 0;
        terminal->events |= TERM_EVENT_CURSOR_CHANGED | TERM_EVENT_SCREEN_CHANGED;
        return;
    }
    terminal->cursor = saved->cursor;
    clamp_cursor(terminal, &terminal->cursor);
    terminal->wrap_pending = saved->wrap_pending;
    if (saved->origin_mode) terminal->modes |= TERM_MODE_ORIGIN;
    else terminal->modes &= ~TERM_MODE_ORIGIN;
    terminal->gl_charset = saved->gl_charset;
    terminal->single_shift = saved->single_shift;
    memcpy(terminal->gsets, saved->gsets, sizeof(terminal->gsets));
    terminal->pen.attrs = saved->attrs;
    terminal->pen.foreground = saved->foreground;
    terminal->pen.background = saved->background;
    terminal->events |= TERM_EVENT_CURSOR_CHANGED | TERM_EVENT_SCREEN_CHANGED;
}

void terminal_discard_image_chunks(TermTerminal *terminal)
{
    free(terminal->image_chunk_buffer);
    terminal->image_chunk_buffer = NULL;
    terminal->image_chunk_length = 0;
    terminal->image_chunk_capacity = 0;
    terminal->image_chunk_id = 0;
}

void terminal_soft_reset(TermTerminal *terminal)
{
    terminal->cursor = (TermCellPoint){0, 0};
    terminal->saved_normal = (TermSavedCursor){0};
    terminal->saved_alternate = (TermSavedCursor){0};
    terminal->wrap_pending = false;
    terminal->scroll_top = 0;
    terminal->scroll_bottom = (uint16_t)(terminal->rows - 1);
    terminal->left_margin = 0;
    terminal->right_margin = (uint16_t)(terminal->columns - 1);
    terminal_hyperlink_unref(terminal, terminal->pen.hyperlink);
    terminal->pen.hyperlink = 0;
    terminal->pen.attrs = TERM_ATTR_NONE;
    terminal->pen.foreground = 0;
    terminal->pen.background = 0;
    terminal->modes = TERM_MODE_AUTOWRAP | TERM_MODE_CURSOR_VISIBLE | TERM_MODE_CURSOR_BLINK_CONTROL | TERM_MODE_ALTERNATE_SCREEN_SWITCH;
    terminal->decsace = 0;
    reset_key_modifier_state(terminal);
    terminal->cursor_style = TERM_CURSOR_BLOCK;
    terminal->cursor_blink = true;
    for (unsigned set = 0; set < 4u; set++) terminal->gsets[set] = 'B';
    terminal->gl_charset = 0;
    terminal->single_shift = 0;
    tab_stops_reset(terminal);
    for (unsigned screen = 0; screen < 2u; screen++) {
        terminal->kitty_keyboard_flags[screen] = 0;
        for (unsigned depth = 0; depth < TERM_KITTY_KEYBOARD_STACK_SIZE; depth++) {
            terminal->kitty_keyboard_stack[screen][depth] = 0;
        }
        terminal->kitty_keyboard_stack_count[screen] = 0;
    }
    terminal->modes &= ~TERM_MODE_SYNCHRONIZED_OUTPUT;
    terminal->osc52_length = 0;
    terminal->osc52_text[0] = '\0';
    terminal->osc52_targets = 0;
    terminal_discard_image_chunks(terminal);
    term_image_payload_release(terminal);
    for (size_t index = 0; index < TERM_IMAGE_MAX_PLACEMENTS; index++) {
        memset(&terminal->image_placements[index], 0, sizeof(terminal->image_placements[index]));
    }
    terminal->events |= TERM_EVENT_CURSOR_CHANGED | TERM_EVENT_SCREEN_CHANGED | TERM_EVENT_IMAGE;
}

static const TermCsiParam *param_at(const TermTerminal *terminal, unsigned index)
{
    if (index >= terminal->parser.param_count) {
        return NULL;
    }
    return &terminal->parser.params[index];
}

static uint16_t param_raw(const TermTerminal *terminal, unsigned index)
{
    const TermCsiParam *param = param_at(terminal, index);
    if (param == NULL || !param->present) {
        return 0;
    }
    return param->value;
}

static bool param_value(const TermTerminal *terminal, unsigned index, uint16_t *value)
{
    const TermCsiParam *param = param_at(terminal, index);
    if (param == NULL || !param->present) {
        return false;
    }
    *value = param->value;
    return true;
}

static uint16_t param_or(const TermTerminal *terminal, unsigned index, uint16_t fallback)
{
    uint16_t value = 0;
    if (!param_value(terminal, index, &value) || value == 0) {
        return fallback;
    }
    return value;
}

static void cursor_up(TermTerminal *terminal, uint16_t amount)
{
    amount = amount == 0 ? 1 : amount;
    uint16_t minimum = (terminal->modes & TERM_MODE_ORIGIN) != 0 ? terminal->scroll_top : 0;
    terminal->cursor.row = amount > terminal->cursor.row - minimum
        ? minimum
        : (uint16_t)(terminal->cursor.row - amount);
    terminal->wrap_pending = false;
    terminal->events |= TERM_EVENT_CURSOR_CHANGED;
}

static void cursor_down(TermTerminal *terminal, uint16_t amount)
{
    amount = amount == 0 ? 1 : amount;
    uint16_t maximum = (terminal->modes & TERM_MODE_ORIGIN) != 0 ? terminal->scroll_bottom : (uint16_t)(terminal->rows - 1);
    uint16_t available = terminal->cursor.row > maximum ? 0 : (uint16_t)(maximum - terminal->cursor.row);
    terminal->cursor.row = (uint16_t)(terminal->cursor.row + (amount > available ? available : amount));
    terminal->wrap_pending = false;
    terminal->events |= TERM_EVENT_CURSOR_CHANGED;
}

static void cursor_forward(TermTerminal *terminal, uint16_t amount)
{
    amount = amount == 0 ? 1 : amount;
    uint16_t edge = (terminal->modes & TERM_MODE_LEFT_RIGHT_MARGINS) != 0 &&
        terminal->cursor.column <= terminal->right_margin ? terminal->right_margin : (uint16_t)(terminal->columns - 1);
    uint16_t available = edge > terminal->cursor.column ? (uint16_t)(edge - terminal->cursor.column) : 0;
    terminal->cursor.column = (uint16_t)(terminal->cursor.column + (amount > available ? available : amount));
    terminal->wrap_pending = false;
    terminal->events |= TERM_EVENT_CURSOR_CHANGED;
}

static void cursor_back(TermTerminal *terminal, uint16_t amount)
{
    amount = amount == 0 ? 1 : amount;
    for (uint16_t step = 0; step < amount; step++) {
        if (!terminal_cursor_back_one(terminal)) break;
    }
    terminal->wrap_pending = false;
    terminal->events |= TERM_EVENT_CURSOR_CHANGED;
}

static void selective_clear_range(TermTerminal *terminal, uint16_t row, uint16_t first, uint16_t last)
{
    if (first > last) return;
    for (uint16_t column = first; column <= last; column++) {
        const TermCell *cell = &terminal->screen[terminal_index(terminal, row, column)];
        if ((cell->attrs & TERM_ATTR_PROTECTED) == 0) {
            terminal_clear_cell(terminal, row, column);
        }
        if (column == UINT16_MAX) break;
    }
    grid_normalize_wide_row(terminal, row);
}

static void selective_erase_line(TermTerminal *terminal, uint16_t mode)
{
    if (mode == 0) {
        selective_clear_range(terminal, terminal->cursor.row, terminal->cursor.column, (uint16_t)(terminal->columns - 1));
    } else if (mode == 1) {
        selective_clear_range(terminal, terminal->cursor.row, 0, terminal->cursor.column);
    } else if (mode == 2) {
        selective_clear_range(terminal, terminal->cursor.row, 0, (uint16_t)(terminal->columns - 1));
    }
    terminal->events |= TERM_EVENT_SCREEN_CHANGED;
}

static void selective_erase_display(TermTerminal *terminal, uint16_t mode)
{
    if (mode == 0) {
        selective_clear_range(terminal, terminal->cursor.row, terminal->cursor.column, (uint16_t)(terminal->columns - 1));
        for (uint16_t row = (uint16_t)(terminal->cursor.row + 1); row < terminal->rows; row++) {
            selective_clear_range(terminal, row, 0, (uint16_t)(terminal->columns - 1));
        }
    } else if (mode == 1) {
        for (uint16_t row = 0; row < terminal->cursor.row; row++) {
            selective_clear_range(terminal, row, 0, (uint16_t)(terminal->columns - 1));
        }
        selective_clear_range(terminal, terminal->cursor.row, 0, terminal->cursor.column);
    } else if (mode == 2) {
        for (uint16_t row = 0; row < terminal->rows; row++) {
            selective_clear_range(terminal, row, 0, (uint16_t)(terminal->columns - 1));
        }
    } else if (mode == 3) {
        grid_clear_scrollback(terminal);
    }
    terminal->events |= TERM_EVENT_SCREEN_CHANGED;
}

static void erase_display(TermTerminal *terminal, uint16_t mode)
{
    if (mode == 0) {
        terminal_clear_range(terminal, terminal->cursor.row, terminal->cursor.column, (uint16_t)(terminal->columns - 1));
        for (uint16_t row = (uint16_t)(terminal->cursor.row + 1); row < terminal->rows; row++) {
            terminal_clear_range(terminal, row, 0, (uint16_t)(terminal->columns - 1));
        }
    } else if (mode == 1) {
        for (uint16_t row = 0; row < terminal->cursor.row; row++) {
            terminal_clear_range(terminal, row, 0, (uint16_t)(terminal->columns - 1));
        }
        terminal_clear_range(terminal, terminal->cursor.row, 0, terminal->cursor.column);
    } else if (mode == 2) {
        for (uint16_t row = 0; row < terminal->rows; row++) {
            terminal_clear_range(terminal, row, 0, (uint16_t)(terminal->columns - 1));
        }
    } else if (mode == 3) {
        grid_clear_scrollback(terminal);
    }
    terminal->events |= TERM_EVENT_SCREEN_CHANGED;
}

static void erase_line(TermTerminal *terminal, uint16_t mode)
{
    if (mode == 0) {
        terminal_clear_range(terminal, terminal->cursor.row, terminal->cursor.column, (uint16_t)(terminal->columns - 1));
    } else if (mode == 1) {
        terminal_clear_range(terminal, terminal->cursor.row, 0, terminal->cursor.column);
    } else if (mode == 2) {
        terminal_clear_range(terminal, terminal->cursor.row, 0, (uint16_t)(terminal->columns - 1));
    }
    terminal->events |= TERM_EVENT_SCREEN_CHANGED;
}

static void assign_pen_color(TermTerminal *terminal, bool foreground, TermColor color)
{
    if (foreground) terminal->pen.foreground = term_color_pack(color);
    else terminal->pen.background = term_color_pack(color);
}

static bool color_from_subparams(const TermCsiParam *param, TermColor *color)
{
    if (param->sub_count < 2 || !param->sub_present[0]) {
        return false;
    }
    uint16_t mode = param->sub[0];
    unsigned count = (unsigned)param->sub_count - 1u;
    if (mode == 5 && count >= 2 && param->sub_present[1]) {
        color->kind = TERM_COLOR_INDEXED;
        color->index = (uint8_t)param->sub[1];
        return true;
    }
    if (mode != 2) {
        return false;
    }

    uint16_t rgb[3] = {0, 0, 0};
    unsigned found = 0;
    for (unsigned i = 1; i < count && found < 3; i++) {
        if (!param->sub_present[i]) {
            continue;
        }
        rgb[found++] = param->sub[i];
    }
    if (found != 3) {
        return false;
    }
    color->kind = TERM_COLOR_RGB;
    color->r = (uint8_t)rgb[0];
    color->g = (uint8_t)rgb[1];
    color->b = (uint8_t)rgb[2];
    return true;
}

static void sgr_rgb_or_indexed(TermTerminal *terminal, bool foreground, unsigned *index)
{
    unsigned base = *index;
    const TermCsiParam *command = param_at(terminal, base);
    if (command == NULL) {
        return;
    }

    TermColor color = term_color_unpack(foreground ? terminal->pen.foreground : terminal->pen.background);
    if (command->sub_count > 1) {
        if (color_from_subparams(command, &color)) {
            assign_pen_color(terminal, foreground, color);
        }
        return;
    }

    uint16_t mode = 0;
    if (!param_value(terminal, base + 1, &mode)) {
        return;
    }
    if (mode == 5) {
        uint16_t value = 0;
        if (param_value(terminal, base + 2, &value)) {
            color.kind = TERM_COLOR_INDEXED;
            color.index = (uint8_t)value;
            *index = base + 2;
        }
    } else if (mode == 2) {
        uint16_t r = 0, g = 0, b = 0;
        if (param_value(terminal, base + 2, &r) &&
            param_value(terminal, base + 3, &g) &&
            param_value(terminal, base + 4, &b)) {
            color.kind = TERM_COLOR_RGB;
            color.r = (uint8_t)r;
            color.g = (uint8_t)g;
            color.b = (uint8_t)b;
            *index = base + 4;
        }
    }
    assign_pen_color(terminal, foreground, color);
}

/* SGR 58/59 underline color: parameters are consumed exactly like SGR 38/48 so
   sequencing stays correct, but the color is deliberately not stored or rendered.
   Storing a third color per cell would grow every cell by 20% for a feature that
   real-world applications essentially never use; memory footprint takes priority.
   Documented in docs/modern-feature-matrix.md. */
static void sgr_consume_underline_color(TermTerminal *terminal, unsigned *index)
{
    unsigned base = *index;
    const TermCsiParam *command = param_at(terminal, base);
    if (command == NULL) {
        return;
    }
    if (command->sub_count > 1) {
        return;
    }
    uint16_t mode = 0;
    if (!param_value(terminal, base + 1, &mode)) {
        return;
    }
    if (mode == 5) {
        uint16_t value = 0;
        if (param_value(terminal, base + 2, &value)) {
            *index = base + 2;
        }
    } else if (mode == 2) {
        uint16_t r = 0, g = 0, b = 0;
        if (param_value(terminal, base + 2, &r) &&
            param_value(terminal, base + 3, &g) &&
            param_value(terminal, base + 4, &b)) {
            *index = base + 4;
        }
    }
}

static void apply_underline_style(TermTerminal *terminal, const TermCsiParam *param)
{
    uint16_t style = 1;
    if (param != NULL && param->sub_count > 1 && param->sub_present[0]) {
        style = param->sub[0];
    }
    terminal->pen.attrs &= (uint16_t)~(TERM_ATTR_UNDERLINE | TERM_ATTR_UNDERLINE_DOUBLE |
                                      TERM_ATTR_UNDERLINE_CURLY | TERM_ATTR_UNDERLINE_DOTTED |
                                      TERM_ATTR_UNDERLINE_DASHED);
    if (style == 0) return;
    if (style == 2) terminal->pen.attrs |= TERM_ATTR_UNDERLINE_DOUBLE;
    else if (style == 3) terminal->pen.attrs |= TERM_ATTR_UNDERLINE_CURLY;
    else if (style == 4) terminal->pen.attrs |= TERM_ATTR_UNDERLINE_DOTTED;
    else if (style == 5) terminal->pen.attrs |= TERM_ATTR_UNDERLINE_DASHED;
    else terminal->pen.attrs |= TERM_ATTR_UNDERLINE;
}

static uint16_t protection_attribute_only(uint16_t attrs)
{
    return attrs & (uint16_t)TERM_ATTR_PROTECTED;
}

static void reset_pen_rendition(TermTerminal *terminal)
{
    terminal->pen.attrs = protection_attribute_only(terminal->pen.attrs);
    terminal->pen.foreground = 0;
    terminal->pen.background = 0;
}

static void push_sgr(TermTerminal *terminal)
{
    if (terminal->sgr_stack_count >= TERM_SGR_STACK_SIZE) return;
    TermSavedSgr *slot = &terminal->sgr_stack[terminal->sgr_stack_count++];
    slot->attrs = terminal->pen.attrs;
    slot->foreground = terminal->pen.foreground;
    slot->background = terminal->pen.background;
    slot->mask = 0xffffffffu;
    slot->save_foreground = true;
    slot->save_background = true;

    if (terminal->parser.param_count != 0 &&
        !(terminal->parser.param_count == 1 && !terminal->parser.params[0].present)) {
        slot->mask = 0;
        slot->save_foreground = false;
        slot->save_background = false;
        for (unsigned i = 0; i < terminal->parser.param_count; i++) {
            uint16_t value = param_raw(terminal, i);
            if (value == 1) slot->mask |= TERM_ATTR_BOLD;
            else if (value == 2) slot->mask |= TERM_ATTR_FAINT;
            else if (value == 3) slot->mask |= TERM_ATTR_ITALIC;
            else if (value == 4) slot->mask |= TERM_ATTR_UNDERLINE | TERM_ATTR_UNDERLINE_DOUBLE | TERM_ATTR_UNDERLINE_CURLY | TERM_ATTR_UNDERLINE_DOTTED | TERM_ATTR_UNDERLINE_DASHED;
            else if (value == 5) slot->mask |= TERM_ATTR_BLINK;
            else if (value == 7) slot->mask |= TERM_ATTR_INVERSE;
            else if (value == 8) slot->mask |= TERM_ATTR_CONCEAL;
            else if (value == 9) slot->mask |= TERM_ATTR_STRIKE;
            else if (value == 21) slot->mask |= TERM_ATTR_UNDERLINE_DOUBLE;
            else if (value == 30) slot->save_foreground = true;
            else if (value == 31) slot->save_background = true;
        }
    }
}

static void pop_sgr(TermTerminal *terminal)
{
    if (terminal->sgr_stack_count == 0) return;
    TermSavedSgr *slot = &terminal->sgr_stack[--terminal->sgr_stack_count];
    uint16_t protected_attr = terminal->pen.attrs & (uint16_t)TERM_ATTR_PROTECTED;
    terminal->pen.attrs = (uint16_t)((terminal->pen.attrs & (uint16_t)~slot->mask) |
                                    (slot->attrs & (uint16_t)slot->mask));
    terminal->pen.attrs = (uint16_t)((terminal->pen.attrs & (uint16_t)~TERM_ATTR_PROTECTED) | protected_attr);
    if (slot->save_foreground) terminal->pen.foreground = slot->foreground;
    if (slot->save_background) terminal->pen.background = slot->background;
    terminal->events |= TERM_EVENT_SCREEN_CHANGED;
}

static void apply_sgr(TermTerminal *terminal)
{
    if (terminal->parser.param_count == 0) {
        reset_pen_rendition(terminal);
        terminal->events |= TERM_EVENT_SCREEN_CHANGED;
        return;
    }

    for (unsigned i = 0; i < terminal->parser.param_count; i++) {
        uint16_t value = param_raw(terminal, i);
        if (value == 0) {
            reset_pen_rendition(terminal);
        } else if (value == 1) terminal->pen.attrs |= TERM_ATTR_BOLD;
        else if (value == 2) terminal->pen.attrs |= TERM_ATTR_FAINT;
        else if (value == 3) terminal->pen.attrs |= TERM_ATTR_ITALIC;
        else if (value == 4) apply_underline_style(terminal, param_at(terminal, i));
        else if (value == 5) terminal->pen.attrs |= TERM_ATTR_BLINK;
        else if (value == 7) terminal->pen.attrs |= TERM_ATTR_INVERSE;
        else if (value == 8) terminal->pen.attrs |= TERM_ATTR_CONCEAL;
        else if (value == 9) terminal->pen.attrs |= TERM_ATTR_STRIKE;
        else if (value == 21) terminal->pen.attrs |= TERM_ATTR_UNDERLINE_DOUBLE;
        else if (value == 22) terminal->pen.attrs &= (uint16_t)~(TERM_ATTR_BOLD | TERM_ATTR_FAINT);
        else if (value == 23) terminal->pen.attrs &= (uint16_t)~TERM_ATTR_ITALIC;
        else if (value == 24) terminal->pen.attrs &= (uint16_t)~(TERM_ATTR_UNDERLINE | TERM_ATTR_UNDERLINE_DOUBLE | TERM_ATTR_UNDERLINE_CURLY | TERM_ATTR_UNDERLINE_DOTTED | TERM_ATTR_UNDERLINE_DASHED);
        else if (value == 25) terminal->pen.attrs &= (uint16_t)~TERM_ATTR_BLINK;
        else if (value == 27) terminal->pen.attrs &= (uint16_t)~TERM_ATTR_INVERSE;
        else if (value == 28) terminal->pen.attrs &= (uint16_t)~TERM_ATTR_CONCEAL;
        else if (value == 29) terminal->pen.attrs &= (uint16_t)~TERM_ATTR_STRIKE;
        else if (value == 53) terminal->pen.attrs |= TERM_ATTR_OVERLINE;
        else if (value == 55) terminal->pen.attrs &= (uint16_t)~TERM_ATTR_OVERLINE;
        else if (value >= 30 && value <= 37) {
            terminal->pen.foreground = term_color_pack((TermColor){TERM_COLOR_INDEXED, (uint8_t)(value - 30), 0, 0, 0});
        } else if (value == 39) {
            terminal->pen.foreground = 0;
        } else if (value >= 40 && value <= 47) {
            terminal->pen.background = term_color_pack((TermColor){TERM_COLOR_INDEXED, (uint8_t)(value - 40), 0, 0, 0});
        } else if (value == 49) {
            terminal->pen.background = 0;
        } else if (value >= 90 && value <= 97) {
            terminal->pen.foreground = term_color_pack((TermColor){TERM_COLOR_INDEXED, (uint8_t)(value - 90 + 8), 0, 0, 0});
        } else if (value >= 100 && value <= 107) {
            terminal->pen.background = term_color_pack((TermColor){TERM_COLOR_INDEXED, (uint8_t)(value - 100 + 8), 0, 0, 0});
        } else if (value == 38) {
            sgr_rgb_or_indexed(terminal, true, &i);
        } else if (value == 48) {
            sgr_rgb_or_indexed(terminal, false, &i);
        } else if (value == 58) {
            sgr_consume_underline_color(terminal, &i);
        }
    }
    terminal->events |= TERM_EVENT_SCREEN_CHANGED;
}

static void clear_visible_screen(TermTerminal *terminal)
{
    for (uint16_t row = 0; row < terminal->rows; row++) {
        terminal_clear_row(terminal, row);
    }
    terminal->events |= TERM_EVENT_SCREEN_CHANGED;
}

bool terminal_ensure_alternate_screen(TermTerminal *terminal)
{
    if (terminal->alternate_screen != NULL) return true;
    size_t count = (size_t)terminal->max_columns * terminal->max_rows;
    TermCell *cells = calloc(count, sizeof(TermCell));
    if (cells == NULL) return false;
    TermCell blank = terminal_blank_like(terminal);
    for (size_t i = 0; i < count; i++) cells[i] = blank;
    terminal->alternate_screen = cells;
    return true;
}

static void store_active_cursor(TermTerminal *terminal)
{
    if (terminal->active_screen == TERM_SCREEN_ALTERNATE) {
        terminal->alternate_cursor = terminal->cursor;
        terminal->alternate_wrap_pending = terminal->wrap_pending;
    } else {
        terminal->normal_cursor = terminal->cursor;
        terminal->normal_wrap_pending = terminal->wrap_pending;
    }
}

static void load_cursor_for_screen(TermTerminal *terminal, TermScreen screen)
{
    if (screen == TERM_SCREEN_ALTERNATE) {
        terminal->cursor = terminal->alternate_cursor;
        terminal->wrap_pending = terminal->alternate_wrap_pending;
    } else {
        terminal->cursor = terminal->normal_cursor;
        terminal->wrap_pending = terminal->normal_wrap_pending;
    }
    clamp_cursor(terminal, &terminal->cursor);
}

static void switch_screen(TermTerminal *terminal, TermScreen target, bool clear_target)
{
    if (terminal->active_screen == target) {
        if (clear_target && target == TERM_SCREEN_ALTERNATE) {
            clear_visible_screen(terminal);
        }
        return;
    }

    if (target == TERM_SCREEN_ALTERNATE && !terminal_ensure_alternate_screen(terminal)) {
        return;
    }
    store_active_cursor(terminal);
    terminal->active_screen = target;
    terminal->screen = target == TERM_SCREEN_ALTERNATE ? terminal->alternate_screen : terminal->normal_screen;
    terminal->screen_order = target == TERM_SCREEN_ALTERNATE ? terminal->alternate_order : terminal->normal_order;
    terminal->screen_wrapped = target == TERM_SCREEN_ALTERNATE ? terminal->alternate_wrapped : terminal->normal_wrapped;
    load_cursor_for_screen(terminal, target);
    if (clear_target) {
        clear_visible_screen(terminal);
    }
    terminal->events |= TERM_EVENT_SCREEN_CHANGED | TERM_EVENT_CURSOR_CHANGED;
}

static TermCellPoint home_position(const TermTerminal *terminal);

static void change_mode(TermTerminal *terminal, TermMode mode, bool enabled)
{
    if (enabled) terminal->modes |= mode;
    else terminal->modes &= ~mode;
}

static void change_mouse_encoding_mode(TermTerminal *terminal, TermMode mode, bool enabled)
{
    if (!enabled) {
        change_mode(terminal, mode, false);
        return;
    }
    TermMode all = TERM_MODE_MOUSE_UTF8 | TERM_MODE_MOUSE_SGR | TERM_MODE_MOUSE_URXVT;
    terminal->modes &= ~all;
    terminal->modes |= (uint32_t)mode;
}

static void change_column_mode(TermTerminal *terminal, bool enabled)
{
    if (enabled && (terminal->modes & TERM_MODE_ALLOW_80_132) == 0) return;
    uint16_t target_columns = enabled ? 132u : 80u;
    if (target_columns > terminal->cap_columns) target_columns = terminal->cap_columns;
    if ((terminal->modes & TERM_MODE_NO_CLEAR_ON_COLUMN_CHANGE) == 0) {
        erase_display(terminal, 2);
        terminal->cursor = (TermCellPoint){0, 0};
        terminal->wrap_pending = false;
    }
    bool resized = target_columns != terminal->columns;
    if (resized && !term_resize(terminal, target_columns, terminal->rows)) return;
    if (enabled) terminal->modes |= TERM_MODE_132_COLUMNS;
    else terminal->modes &= ~TERM_MODE_132_COLUMNS;
    if (resized) terminal->events |= TERM_EVENT_SIZE_CHANGED;
}

static void apply_private_mode(TermTerminal *terminal, uint16_t mode, bool enabled)
{
    switch (mode) {
        case 3:
            change_column_mode(terminal, enabled);
            break;
        case 5:
            change_mode(terminal, TERM_MODE_REVERSE_VIDEO, enabled);
            terminal->events |= TERM_EVENT_SCREEN_CHANGED;
            break;
        case 1:
            change_mode(terminal, TERM_MODE_APPLICATION_CURSOR, enabled);
            break;
        case 6:
            change_mode(terminal, TERM_MODE_ORIGIN, enabled);
            terminal->cursor = home_position(terminal);
            terminal->wrap_pending = false;
            terminal->events |= TERM_EVENT_CURSOR_CHANGED;
            break;
        case 7:
            change_mode(terminal, TERM_MODE_AUTOWRAP, enabled);
            break;
        case 25:
            change_mode(terminal, TERM_MODE_CURSOR_VISIBLE, enabled);
            terminal->events |= TERM_EVENT_CURSOR_CHANGED;
            break;
        case 45:
            change_mode(terminal, TERM_MODE_REVERSE_WRAP, enabled);
            break;
        case 47:
            if ((terminal->modes & TERM_MODE_ALTERNATE_SCREEN_SWITCH) != 0) {
                if (enabled) switch_screen(terminal, TERM_SCREEN_ALTERNATE, false);
                else switch_screen(terminal, TERM_SCREEN_NORMAL, false);
            }
            break;
        case 9:
            change_mode(terminal, TERM_MODE_MOUSE_X10, enabled);
            break;
        case 1000:
            change_mode(terminal, TERM_MODE_MOUSE_CLICK, enabled);
            break;
        case 1002:
            change_mode(terminal, TERM_MODE_MOUSE_DRAG, enabled);
            break;
        case 1003:
            change_mode(terminal, TERM_MODE_MOUSE_ANY, enabled);
            break;
        case 1004:
            change_mode(terminal, TERM_MODE_FOCUS_EVENTS, enabled);
            break;
        case 1005:
            change_mouse_encoding_mode(terminal, TERM_MODE_MOUSE_UTF8, enabled);
            break;
        case 1006:
            change_mouse_encoding_mode(terminal, TERM_MODE_MOUSE_SGR, enabled);
            break;
        case 1015:
            change_mouse_encoding_mode(terminal, TERM_MODE_MOUSE_URXVT, enabled);
            break;
        case 1016:
            change_mode(terminal, TERM_MODE_MOUSE_PIXELS, enabled);
            break;
        case 1007:
            change_mode(terminal, TERM_MODE_ALTERNATE_SCROLL, enabled);
            break;
        case 1010:
            change_mode(terminal, TERM_MODE_SCROLL_ON_OUTPUT, enabled);
            break;
        case 1011:
            change_mode(terminal, TERM_MODE_SCROLL_ON_KEYPRESS, enabled);
            break;
        case 1037:
            change_mode(terminal, TERM_MODE_DELETE_SENDS_DEL, enabled);
            break;
        case 1042:
            change_mode(terminal, TERM_MODE_BELL_URGENT, enabled);
            break;
        case 1041:
            change_mode(terminal, TERM_MODE_SELECT_TO_CLIPBOARD, enabled);
            break;
        case 1043:
            change_mode(terminal, TERM_MODE_BELL_RAISES_WINDOW, enabled);
            break;
        case 1045:
            change_mode(terminal, TERM_MODE_REVERSE_WRAP_EXTENDED, enabled);
            break;
        case 2031:
        change_mode(terminal, TERM_MODE_COLOR_SCHEME_NOTIFICATIONS, enabled);
        break;
    case 1046:
            change_mode(terminal, TERM_MODE_ALTERNATE_SCREEN_SWITCH, enabled);
            if (!enabled) switch_screen(terminal, TERM_SCREEN_NORMAL, false);
            break;
        case 1047:
            if ((terminal->modes & TERM_MODE_ALTERNATE_SCREEN_SWITCH) != 0) {
                if (enabled) {
                    switch_screen(terminal, TERM_SCREEN_ALTERNATE, false);
                } else {
                    if (terminal->active_screen == TERM_SCREEN_ALTERNATE) {
                        clear_visible_screen(terminal);
                    }
                    switch_screen(terminal, TERM_SCREEN_NORMAL, false);
                }
            }
            break;
        case 1048:
            if ((terminal->modes & TERM_MODE_ALTERNATE_SCREEN_SWITCH) != 0) {
                if (enabled) terminal_save_cursor(terminal);
                else terminal_restore_cursor(terminal);
            }
            break;
        case 12:
            change_mode(terminal, TERM_MODE_CURSOR_BLINK_CONTROL, enabled);
            terminal->events |= TERM_EVENT_CURSOR_CHANGED;
            break;
        case 40:
            change_mode(terminal, TERM_MODE_ALLOW_80_132, enabled);
            break;
        case 95:
            change_mode(terminal, TERM_MODE_NO_CLEAR_ON_COLUMN_CHANGE, enabled);
            break;
        case 66:
            change_mode(terminal, TERM_MODE_APPLICATION_KEYPAD, enabled);
            break;
        case 67:
            change_mode(terminal, TERM_MODE_BACKARROW_SENDS_BACKSPACE, enabled);
            break;
        case 69:
            change_mode(terminal, TERM_MODE_LEFT_RIGHT_MARGINS, enabled);
            if (!enabled) {
                terminal->left_margin = 0;
                terminal->right_margin = (uint16_t)(terminal->columns - 1);
            }
            break;
        case 1049:
            if ((terminal->modes & TERM_MODE_ALTERNATE_SCREEN_SWITCH) != 0) {
                if (enabled) {
                    terminal_save_cursor(terminal);
                    switch_screen(terminal, TERM_SCREEN_ALTERNATE, true);
                } else {
                    switch_screen(terminal, TERM_SCREEN_NORMAL, false);
                    terminal_restore_cursor(terminal);
                }
            }
            break;
        case 2004:
            change_mode(terminal, TERM_MODE_BRACKETED_PASTE, enabled);
            break;
        case 2026:
            change_mode(terminal, TERM_MODE_SYNCHRONIZED_OUTPUT, enabled);
            if (!enabled) terminal->events |= TERM_EVENT_SCREEN_CHANGED;
            break;
    default:
        break;
    }
}

static const uint16_t xtsave_mode_table[TERM_XTSAVE_SLOTS] = {
    1, 3, 5, 6, 7, 9, 12, 25, 45, 47, 66, 67, 69, 1000, 1045, 1002, 1003, 1004, 1005, 1006, 1007, 1010, 1011, 1037, 1041, 1042, 1043, 1015, 1016, 1046, 1047, 1049, 2004, 2026
};

static int private_mode_slot(uint16_t mode)
{
    for (unsigned index = 0; index < TERM_XTSAVE_SLOTS; index++) {
        if (xtsave_mode_table[index] == mode) return (int)index;
    }
    return -1;
}

static bool private_mode_state(const TermTerminal *terminal, uint16_t mode, bool *enabled)
{
    TermMode mask;
    switch (mode) {
    case 1: mask = TERM_MODE_APPLICATION_CURSOR; break;
    case 3: mask = TERM_MODE_132_COLUMNS; break;
    case 5: mask = TERM_MODE_REVERSE_VIDEO; break;
    case 6: mask = TERM_MODE_ORIGIN; break;
    case 7: mask = TERM_MODE_AUTOWRAP; break;
    case 9: mask = TERM_MODE_MOUSE_X10; break;
    case 12: mask = TERM_MODE_CURSOR_BLINK_CONTROL; break;
    case 25: mask = TERM_MODE_CURSOR_VISIBLE; break;
    case 45: mask = TERM_MODE_REVERSE_WRAP; break;
    case 66: mask = TERM_MODE_APPLICATION_KEYPAD; break;
    case 67: mask = TERM_MODE_BACKARROW_SENDS_BACKSPACE; break;
    case 69: mask = TERM_MODE_LEFT_RIGHT_MARGINS; break;
    case 47:
    case 1047:
    case 1049:
        *enabled = terminal->active_screen == TERM_SCREEN_ALTERNATE;
        return true;
    case 1000: mask = TERM_MODE_MOUSE_CLICK; break;
    case 1002: mask = TERM_MODE_MOUSE_DRAG; break;
    case 1003: mask = TERM_MODE_MOUSE_ANY; break;
    case 1004: mask = TERM_MODE_FOCUS_EVENTS; break;
    case 1005: mask = TERM_MODE_MOUSE_UTF8; break;
    case 1006: mask = TERM_MODE_MOUSE_SGR; break;
    case 1007: mask = TERM_MODE_ALTERNATE_SCROLL; break;
    case 1010: mask = TERM_MODE_SCROLL_ON_OUTPUT; break;
    case 1011: mask = TERM_MODE_SCROLL_ON_KEYPRESS; break;
    case 1037: mask = TERM_MODE_DELETE_SENDS_DEL; break;
    case 1041: mask = TERM_MODE_SELECT_TO_CLIPBOARD; break;
    case 1042: mask = TERM_MODE_BELL_URGENT; break;
    case 1043: mask = TERM_MODE_BELL_RAISES_WINDOW; break;
    case 1015: mask = TERM_MODE_MOUSE_URXVT; break;
    case 1016: mask = TERM_MODE_MOUSE_PIXELS; break;
    case 1020:
        *enabled = true;
        return true;
    case 1021:
        *enabled = false;
        return true;
    case 1022:
    case 1023:
        *enabled = true;
        return true;
    case 1045: mask = TERM_MODE_REVERSE_WRAP_EXTENDED; break;
    case 1046: mask = TERM_MODE_ALTERNATE_SCREEN_SWITCH; break;
    case 2004: mask = TERM_MODE_BRACKETED_PASTE; break;
    case 2026: mask = TERM_MODE_SYNCHRONIZED_OUTPUT; break;
    default: return false;
    }
    *enabled = (terminal->modes & mask) != 0;
    return true;
}

static void save_private_modes(TermTerminal *terminal)
{
    unsigned count = terminal->parser.param_count == 0 ? 1u : terminal->parser.param_count;
    for (unsigned i = 0; i < count; i++) {
        int slot = private_mode_slot(param_raw(terminal, i));
        bool enabled = false;
        if (slot >= 0 && private_mode_state(terminal, param_raw(terminal, i), &enabled)) {
            terminal->xt_saved_modes[slot] = enabled ? 1u : 0u;
        }
    }
}

static void restore_private_modes(TermTerminal *terminal)
{
    unsigned count = terminal->parser.param_count == 0 ? 1u : terminal->parser.param_count;
    for (unsigned i = 0; i < count; i++) {
        uint16_t mode = param_raw(terminal, i);
        int slot = private_mode_slot(mode);
        if (slot >= 0) {
            apply_private_mode(terminal, mode, terminal->xt_saved_modes[slot] != 0);
        }
    }
}

static void report_private_mode_state(TermTerminal *terminal)
{
    unsigned count = terminal->parser.param_count == 0 ? 1u : terminal->parser.param_count;
    for (unsigned i = 0; i < count; i++) {
        uint16_t mode = param_raw(terminal, i);
        bool enabled = false;
        unsigned state = private_mode_state(terminal, mode, &enabled) ? (enabled ? 1u : 2u) : 0u;
        char response[48];
        int length = snprintf(response, sizeof(response), "\x1b[?%u;%u$y",
                              (unsigned)mode, state);
        if (length > 0 && (size_t)length < sizeof(response)) {
            terminal_queue_output(terminal, response);
        }
    }
}

static void set_private_mode(TermTerminal *terminal, bool enabled)
{
    unsigned count = terminal->parser.param_count == 0 ? 1u : terminal->parser.param_count;
    for (unsigned i = 0; i < count; i++) {
        apply_private_mode(terminal, param_raw(terminal, i), enabled);
    }
}

static TermCellPoint home_position(const TermTerminal *terminal)
{
    return (TermCellPoint){
        (terminal->modes & TERM_MODE_ORIGIN) != 0 ? terminal->scroll_top : 0,
        (terminal->modes & (TERM_MODE_ORIGIN | TERM_MODE_LEFT_RIGHT_MARGINS)) ==
            (TERM_MODE_ORIGIN | TERM_MODE_LEFT_RIGHT_MARGINS) ? terminal->left_margin : 0,
    };
}

static void set_modify_key_mode(TermTerminal *terminal, unsigned category, bool has_value, uint16_t value, uint8_t ignore)
{
    if (!valid_key_category(category)) return;
    if (!has_value) {
        terminal->modify_key_modes[category] = (int8_t)default_modify_key_mode(category);
        terminal->modify_key_ignore[category] = 0;
        return;
    }
    uint16_t limit = category == 0u ? 16u : (category == 4u ? 4u : 5u);
    if (value < limit) {
        terminal->modify_key_modes[category] = (int8_t)value;
        terminal->modify_key_ignore[category] = category == 0u ? 0 : ignore;
    }
}

static void queue_modify_key_report(TermTerminal *terminal, unsigned category)
{
    if (!valid_key_category(category)) return;
    char response[48];
    int length;
    int mode = terminal->modify_key_modes[category];
    unsigned ignore = terminal->modify_key_ignore[category];
    if (ignore != 0) {
        length = snprintf(response, sizeof(response), "\x1b[>%u;%d:%um", category, mode, ignore);
    } else {
        length = snprintf(response, sizeof(response), "\x1b[>%u;%dm", category, mode);
    }
    if (length > 0 && (size_t)length < sizeof(response)) terminal_queue_output(terminal, response);
}

static void queue_format_key_report(TermTerminal *terminal, unsigned category)
{
    if (!valid_key_category(category)) return;
    char response[32];
    int length;
    unsigned format = terminal->format_key_modes[category];
    if (format == 0) {
        length = snprintf(response, sizeof(response), "\x1b[>%uf", category);
    } else {
        length = snprintf(response, sizeof(response), "\x1b[>%u;%uf", category, format);
    }
    if (length > 0 && (size_t)length < sizeof(response)) terminal_queue_output(terminal, response);
}

typedef struct TermRect {
    uint16_t top;
    uint16_t left;
    uint16_t bottom;
    uint16_t right;
} TermRect;

static uint16_t rect_coordinate(TermTerminal *terminal, unsigned index, bool row, bool upper)
{
    bool origin = (terminal->modes & TERM_MODE_ORIGIN) != 0;
    int minimum = row ? (origin ? terminal->scroll_top : 0)
                      : (origin ? terminal->left_margin : 0);
    int maximum = row ? (origin ? terminal->scroll_bottom : (int)terminal->rows - 1)
                      : (origin ? terminal->right_margin : (int)terminal->columns - 1);
    int margin = row ? (origin ? terminal->scroll_top : 0)
                     : (origin ? terminal->left_margin : 0);
    int value = param_raw(terminal, index);
    if (value <= 0) {
        value = (upper ? minimum : maximum) + 1;
    } else {
        value += margin;
    }
    if (value < minimum + 1) value = minimum + 1;
    if (value > maximum + 1) value = maximum + 1;
    return (uint16_t)(value - 1);
}

static bool parse_rectangle(TermTerminal *terminal, unsigned first_param, TermRect *rect)
{
    rect->top = rect_coordinate(terminal, first_param, true, true);
    rect->left = rect_coordinate(terminal, first_param + 1u, false, true);
    rect->bottom = rect_coordinate(terminal, first_param + 2u, true, false);
    rect->right = rect_coordinate(terminal, first_param + 3u, false, false);
    return rect->top <= rect->bottom && rect->left <= rect->right;
}

static void rectangle_fill(TermTerminal *terminal, const TermRect *rect, uint32_t scalar, bool selective)
{
    int width = scalar < 0x110000u ? term_unicode_width(scalar) : 0;
    if (width <= 0) {
        scalar = ' ';
        width = 1;
    }
    for (uint16_t row = rect->top; row <= rect->bottom; row++) {
        for (uint16_t column = rect->left; column <= rect->right; column++) {
            const TermCell *existing = &terminal->screen[terminal_index(terminal, row, column)];
            if (selective && (existing->attrs & TERM_ATTR_PROTECTED) != 0) {
                if (column == UINT16_MAX) break;
                continue;
            }
            TermCell cell = terminal_blank_like(terminal);
            cell.foreground = existing->foreground;
            cell.background = existing->background;
            if (width == 2 && column < rect->right) {
                cell.scalar = scalar;
                cell.width = 2;
                cell.drawn = true;
                terminal_assign_cell(terminal, row, column, cell);
                TermCell continuation = terminal_blank_like(terminal);
                continuation.width = 0;
                continuation.continuation = true;
                continuation.drawn = true;
                terminal_assign_cell(terminal, row, (uint16_t)(column + 1u), continuation);
                column++;
            } else {
                cell.scalar = width == 2 ? ' ' : scalar;
                cell.width = 1;
                cell.drawn = true;
                terminal_assign_cell(terminal, row, column, cell);
            }
            if (column == UINT16_MAX) break;
        }
        grid_normalize_wide_row(terminal, row);
        if (row == UINT16_MAX) break;
    }
    terminal->events |= TERM_EVENT_SCREEN_CHANGED;
}

static void rectangle_copy(TermTerminal *terminal, const TermRect *source)
{
    TermRect target;
    target.top = rect_coordinate(terminal, 5, true, true);
    target.left = rect_coordinate(terminal, 6, false, true);
    target.bottom = target.top;
    target.right = target.left;
    uint16_t height = (uint16_t)(source->bottom - source->top + 1u);
    uint16_t width = (uint16_t)(source->right - source->left + 1u);
    size_t count = (size_t)height * width;
    TermCell *copy = calloc(count, sizeof(TermCell));
    if (copy == NULL) return;

    for (uint16_t row = 0; row < height; row++) {
        for (uint16_t column = 0; column < width; column++) {
            TermCell cell = terminal->screen[terminal_index(terminal, (uint16_t)(source->top + row), (uint16_t)(source->left + column))];
            terminal_cell_ref(terminal, cell);
            copy[(size_t)row * width + column] = cell;
        }
    }

    bool origin = (terminal->modes & TERM_MODE_ORIGIN) != 0;
    uint16_t max_row = origin ? terminal->scroll_bottom : (uint16_t)(terminal->rows - 1);
    uint16_t max_column = origin ? terminal->right_margin : (uint16_t)(terminal->columns - 1);
    for (uint16_t row = 0; row < height && target.top + row <= max_row; row++) {
        for (uint16_t column = 0; column < width && target.left + column <= max_column; column++) {
            terminal_assign_cell(terminal, (uint16_t)(target.top + row), (uint16_t)(target.left + column),
                                 copy[(size_t)row * width + column]);
        }
        grid_normalize_wide_row(terminal, (uint16_t)(target.top + row));
    }
    for (size_t i = 0; i < count; i++) {
        terminal_cell_unref(terminal, copy[i]);
    }
    free(copy);
    terminal->events |= TERM_EVENT_SCREEN_CHANGED;
}

static uint16_t rectangle_attr_mask(uint16_t value)
{
    switch (value) {
    case 0: return TERM_ATTR_BOLD | TERM_ATTR_UNDERLINE | TERM_ATTR_BLINK | TERM_ATTR_INVERSE;
    case 1: return TERM_ATTR_BOLD;
    case 4: return TERM_ATTR_UNDERLINE;
    case 5: return TERM_ATTR_BLINK;
    case 7: return TERM_ATTR_INVERSE;
    case 8: return TERM_ATTR_CONCEAL;
    default: return 0;
    }
}

static void rectangle_change_attributes(TermTerminal *terminal, const TermRect *rect, bool reverse)
{
    bool exact = terminal->decsace == 2;
    for (uint16_t row = rect->top; row <= rect->bottom; row++) {
        uint16_t left = exact || row == rect->top ? rect->left : 0;
        uint16_t right = exact || row == rect->bottom ? rect->right : (uint16_t)(terminal->columns - 1);
        for (uint16_t column = left; column <= right; column++) {
            TermCell cell = terminal->screen[terminal_index(terminal, row, column)];
            if (!cell.drawn) {
                if (!exact) {
                    if (column == UINT16_MAX) break;
                    continue;
                }
                cell.scalar = ' ';
                cell.width = 1;
                cell.continuation = false;
                cell.drawn = true;
            }
            for (unsigned index = 4; index < terminal->parser.param_count; index++) {
                uint16_t mask = rectangle_attr_mask(param_raw(terminal, index));
                if (reverse) cell.attrs ^= mask;
                else if (param_raw(terminal, index) == 0) cell.attrs &= (uint16_t)~mask;
                else cell.attrs |= mask;
            }
            terminal_assign_cell(terminal, row, column, cell);
            if (column == UINT16_MAX) break;
        }
        grid_normalize_wide_row(terminal, row);
        if (row == UINT16_MAX) break;
    }
    terminal->events |= TERM_EVENT_SCREEN_CHANGED;
}

static void cursor_set_row_absolute(TermTerminal *terminal, uint16_t row)
{
    terminal->cursor.row = row == 0 ? 0 : (uint16_t)(row - 1);
    if ((terminal->modes & TERM_MODE_ORIGIN) != 0) {
        uint32_t origin_row = (uint32_t)terminal->scroll_top + terminal->cursor.row;
        terminal->cursor.row = origin_row > terminal->scroll_bottom ? terminal->scroll_bottom : (uint16_t)origin_row;
    } else if (terminal->cursor.row >= terminal->rows) {
        terminal->cursor.row = (uint16_t)(terminal->rows - 1);
    }
    terminal->wrap_pending = false;
    terminal->events |= TERM_EVENT_CURSOR_CHANGED;
}

static void cursor_set_column_absolute(TermTerminal *terminal, uint16_t column)
{
    terminal->cursor.column = column == 0 ? 0 : (uint16_t)(column - 1);
    if ((terminal->modes & (TERM_MODE_ORIGIN | TERM_MODE_LEFT_RIGHT_MARGINS)) ==
        (TERM_MODE_ORIGIN | TERM_MODE_LEFT_RIGHT_MARGINS)) {
        uint32_t origin_column = (uint32_t)terminal->left_margin + terminal->cursor.column;
        terminal->cursor.column = origin_column > terminal->right_margin ? terminal->right_margin : (uint16_t)origin_column;
    } else if (terminal->cursor.column >= terminal->columns) {
        terminal->cursor.column = (uint16_t)(terminal->columns - 1);
    }
    terminal->wrap_pending = false;
    terminal->events |= TERM_EVENT_CURSOR_CHANGED;
}

static void repeat_last_graphic(TermTerminal *terminal, uint16_t count)
{
    if (count == 0) count = 1;
    uint8_t length = terminal->parser.repeat_length;
    if (length == 0) return;
    uint32_t scalars[TERM_COMPOSED_MAX_SCALARS];
    memcpy(scalars, terminal->parser.repeat_scalars, (size_t)length * sizeof(scalars[0]));
    for (uint16_t repeat = 0; repeat < count; repeat++) {
        for (uint8_t index = 0; index < length; index++) {
            terminal_put_scalar(terminal, scalars[index]);
        }
    }
}

static void terminal_push_title(TermTerminal *terminal, uint16_t slot)
{
    if (slot != 0 && slot <= TERM_TITLE_STACK_SIZE) {
        memcpy(terminal->title_stack[slot - 1u], terminal->title, TERM_TITLE_CAPACITY);
        if (slot > terminal->title_stack_count) terminal->title_stack_count = (uint8_t)slot;
        return;
    }
    if (terminal->title_stack_count == TERM_TITLE_STACK_SIZE) {
        memmove(terminal->title_stack[0], terminal->title_stack[1],
                (TERM_TITLE_STACK_SIZE - 1u) * TERM_TITLE_CAPACITY);
        terminal->title_stack_count--;
    }
    memcpy(terminal->title_stack[terminal->title_stack_count], terminal->title, TERM_TITLE_CAPACITY);
    terminal->title_stack_count++;
}

static void terminal_pop_title(TermTerminal *terminal, uint16_t slot)
{
    if (slot != 0 && slot <= TERM_TITLE_STACK_SIZE) {
        if (slot <= terminal->title_stack_count) {
            memcpy(terminal->title, terminal->title_stack[slot - 1u], TERM_TITLE_CAPACITY);
            terminal->events |= TERM_EVENT_TITLE_CHANGED;
        }
        return;
    }
    if (terminal->title_stack_count != 0) {
        terminal->title_stack_count--;
        memcpy(terminal->title, terminal->title_stack[terminal->title_stack_count], TERM_TITLE_CAPACITY);
        terminal->events |= TERM_EVENT_TITLE_CHANGED;
    }
}

static uint32_t checksum_cell_value(const TermCell *cell, uint8_t mode)
{
    if ((mode & 0x10u) != 0) return cell->scalar;
    if (terminal_composed_scalar(cell->scalar)) return 0;
    return cell->scalar & 0xffu;
}

static void report_rectangle_sgr(TermTerminal *terminal)
{
    TermRect rect;
    if (!parse_rectangle(terminal, 0, &rect)) return;
    bool first = true;
    uint16_t common_attrs = UINT16_MAX;
    uint32_t common_foreground = 0;
    uint32_t common_background = 0;
    bool same_foreground = true;
    bool same_background = true;
    for (uint16_t row = rect.top; row <= rect.bottom; row++) {
        for (uint16_t column = rect.left; column <= rect.right; column++) {
            const TermCell *cell = &terminal->screen[terminal_index(terminal, row, column)];
            if (first) {
                common_attrs = cell->attrs;
                common_foreground = cell->foreground;
                common_background = cell->background;
                first = false;
            } else {
                common_attrs &= cell->attrs;
                if (common_foreground != cell->foreground) same_foreground = false;
                if (common_background != cell->background) same_background = false;
            }
            if (column == UINT16_MAX) break;
        }
        if (row == UINT16_MAX) break;
    }
    if (first) return;

    char response[192];
    size_t used = 0;
    int length = snprintf(response, sizeof(response), "\x1b[0");
    if (length <= 0) return;
    used = (size_t)length;
#define APPEND_SGR(text) do { \
        length = snprintf(response + used, sizeof(response) - used, text); \
        if (length <= 0 || (size_t)length >= sizeof(response) - used) return; \
        used += (size_t)length; \
    } while (0)
    if ((common_attrs & TERM_ATTR_BOLD) != 0) APPEND_SGR(";1");
    if ((common_attrs & TERM_ATTR_UNDERLINE) != 0) APPEND_SGR(";4");
    if ((common_attrs & TERM_ATTR_BLINK) != 0) APPEND_SGR(";5");
    if ((common_attrs & TERM_ATTR_INVERSE) != 0) APPEND_SGR(";7");
    if ((common_attrs & TERM_ATTR_CONCEAL) != 0) APPEND_SGR(";8");
    if ((common_attrs & TERM_ATTR_FAINT) != 0) APPEND_SGR(";2");
    if ((common_attrs & TERM_ATTR_ITALIC) != 0) APPEND_SGR(";3");
    if ((common_attrs & TERM_ATTR_STRIKE) != 0) APPEND_SGR(";9");
    if ((common_attrs & TERM_ATTR_UNDERLINE_DOUBLE) != 0) APPEND_SGR(";21");
    if (same_foreground) {
        TermColor color = term_color_unpack(common_foreground);
        if (color.kind == TERM_COLOR_INDEXED) {
            if (color.index < 8) length = snprintf(response + used, sizeof(response) - used, ";3%u", (unsigned)color.index);
            else if (color.index < 16) length = snprintf(response + used, sizeof(response) - used, ";9%u", (unsigned)(color.index - 8u));
            else length = snprintf(response + used, sizeof(response) - used, ";38:5:%u", (unsigned)color.index);
            if (length <= 0 || (size_t)length >= sizeof(response) - used) return;
            used += (size_t)length;
        } else if (color.kind == TERM_COLOR_RGB) {
            length = snprintf(response + used, sizeof(response) - used, ";38:2::%u:%u:%u",
                              (unsigned)color.r, (unsigned)color.g, (unsigned)color.b);
            if (length <= 0 || (size_t)length >= sizeof(response) - used) return;
            used += (size_t)length;
        }
    }
    if (same_background) {
        TermColor color = term_color_unpack(common_background);
        if (color.kind == TERM_COLOR_INDEXED) {
            if (color.index < 8) length = snprintf(response + used, sizeof(response) - used, ";4%u", (unsigned)color.index);
            else if (color.index < 16) length = snprintf(response + used, sizeof(response) - used, ";10%u", (unsigned)(color.index - 8u));
            else length = snprintf(response + used, sizeof(response) - used, ";48:5:%u", (unsigned)color.index);
            if (length <= 0 || (size_t)length >= sizeof(response) - used) return;
            used += (size_t)length;
        } else if (color.kind == TERM_COLOR_RGB) {
            length = snprintf(response + used, sizeof(response) - used, ";48:2::%u:%u:%u",
                              (unsigned)color.r, (unsigned)color.g, (unsigned)color.b);
            if (length <= 0 || (size_t)length >= sizeof(response) - used) return;
            used += (size_t)length;
        }
    }
#undef APPEND_SGR
    if (used + 2u < sizeof(response)) {
        response[used++] = 'm';
        response[used] = '\0';
        terminal_queue_output(terminal, response);
    }
}

static void report_rectangle_checksum(TermTerminal *terminal)
{
    TermRect rect;
    if (!parse_rectangle(terminal, 2, &rect)) return;
    uint8_t mode = terminal->checksum_mode;
    /* the checksum is defined mod 2^16, so accumulate in unsigned wrapping
       arithmetic — signed int overflowed on large rectangles (UB) */
    unsigned total = 0;
    unsigned trimmed = 0;
    for (uint16_t row = rect.top; row <= rect.bottom; row++) {
        bool first = true;
        int embedded = 0;
        for (uint16_t column = rect.left; column <= rect.right; column++) {
            const TermCell *cell = &terminal->screen[terminal_index(terminal, row, column)];
            int value;
            if (!cell->drawn) {
                if ((mode & (0x04u | 0x08u)) == 0) {
                    if (column == UINT16_MAX) break;
                    continue;
                }
                value = ' ';
            } else {
                value = (int)checksum_cell_value(cell, mode);
            }
            if ((mode & 0x02u) == 0) {
                if ((cell->attrs & TERM_ATTR_PROTECTED) != 0) value += 0x04;
                if ((cell->attrs & TERM_ATTR_CONCEAL) != 0) value += 0x08;
                if ((cell->attrs & TERM_ATTR_UNDERLINE) != 0) value += 0x10;
                if ((cell->attrs & TERM_ATTR_INVERSE) != 0) value += 0x20;
                if ((cell->attrs & TERM_ATTR_BLINK) != 0) value += 0x40;
                if ((cell->attrs & TERM_ATTR_BOLD) != 0) value += 0x80;
            }
            if (first || value != ' ') {
                trimmed += (unsigned)value + (unsigned)embedded;
                embedded = 0;
            } else if ((mode & 0x04u) != 0) {
                embedded += value;
            }
            total += (unsigned)value;
            first = (mode & 0x04u) != 0;
            if (column == UINT16_MAX) break;
        }
        if (row == UINT16_MAX) break;
    }
    if ((mode & 0x04u) == 0) total = trimmed;
    if ((mode & 0x01u) == 0) total = 0u - total;
    unsigned checksum = total & 0xffffu;
    char response[64];
    int length = snprintf(response, sizeof(response), "\x1bP%u!~%04X\x1b\\",
                          (unsigned)param_or(terminal, 0, 0), checksum);
    if (length > 0 && (size_t)length < sizeof(response)) terminal_queue_output(terminal, response);
}

static void palette_snapshot_capture(TermTerminal *terminal, TermPaletteSnapshot *snapshot)
{
    memcpy(snapshot->palette, terminal->palette, sizeof(snapshot->palette));
    memcpy(snapshot->foreground_rgb, terminal->foreground_rgb, 3);
    memcpy(snapshot->background_rgb, terminal->background_rgb, 3);
    memcpy(snapshot->cursor_rgb, terminal->cursor_rgb, 3);
}

static bool palette_snapshot_restore(TermTerminal *terminal, const TermPaletteSnapshot *snapshot)
{
    bool changed = memcmp(terminal->palette, snapshot->palette, sizeof(terminal->palette)) != 0 ||
        memcmp(terminal->foreground_rgb, snapshot->foreground_rgb, 3) != 0 ||
        memcmp(terminal->background_rgb, snapshot->background_rgb, 3) != 0 ||
        memcmp(terminal->cursor_rgb, snapshot->cursor_rgb, 3) != 0;
    memcpy(terminal->palette, snapshot->palette, sizeof(terminal->palette));
    memcpy(terminal->foreground_rgb, snapshot->foreground_rgb, 3);
    memcpy(terminal->background_rgb, snapshot->background_rgb, 3);
    memcpy(terminal->cursor_rgb, snapshot->cursor_rgb, 3);
    if (changed) terminal->events |= TERM_EVENT_COLOR_CHANGED | TERM_EVENT_SCREEN_CHANGED;
    return changed;
}

static TermPaletteStack *palette_stack_ensure(TermTerminal *terminal)
{
    if (terminal->palette_stack == NULL) {
        terminal->palette_stack = calloc(1, sizeof(TermPaletteStack));
    }
    return terminal->palette_stack;
}

static void palette_stack_push(TermTerminal *terminal)
{
    unsigned count = terminal->parser.param_count == 0 ? 1u : terminal->parser.param_count;
    for (unsigned index = 0; index < count; index++) {
        int value = terminal->parser.param_count == 0 ? 0 : (int)param_raw(terminal, index);
        TermPaletteStack *stack = palette_stack_ensure(terminal);
        if (stack == NULL) return;
        int actual = value <= 0 ? stack->used : value - 1;
        if (actual < 0 || actual >= 10) continue;
        palette_snapshot_capture(terminal, &stack->snapshots[actual]);
        if (value <= 0) {
            if (stack->used < 10) stack->used++;
            if (stack->last < stack->used) stack->last = stack->used;
        } else {
            stack->used = (uint8_t)value;
        }
    }
}

static void palette_stack_pop(TermTerminal *terminal)
{
    unsigned count = terminal->parser.param_count == 0 ? 1u : terminal->parser.param_count;
    for (unsigned index = 0; index < count; index++) {
        int value = terminal->parser.param_count == 0 ? 0 : (int)param_raw(terminal, index);
        TermPaletteStack *stack = terminal->palette_stack;
        if (stack == NULL) return;
        int actual = value <= 0 ? (int)stack->used - 1 : value - 1;
        if (actual < 0 || actual >= 10) continue;
        palette_snapshot_restore(terminal, &stack->snapshots[actual]);
        stack->used = (uint8_t)actual;
    }
}

static void palette_stack_report(TermTerminal *terminal)
{
    uint8_t used = terminal->palette_stack != NULL ? terminal->palette_stack->used : 0;
    uint8_t last = terminal->palette_stack != NULL ? terminal->palette_stack->last : 0;
    char response[48];
    int length = snprintf(response, sizeof(response), "\x1b[?%u;%u#Q", (unsigned)used, (unsigned)last);
    if (length > 0 && (size_t)length < sizeof(response)) terminal_queue_output(terminal, response);
}

static void terminal_execute_window_report(TermTerminal *terminal)
{
    uint16_t operation = param_or(terminal, 0, 0);
    char response[TERM_TITLE_CAPACITY + 16u];
    if (operation == 18) {
        int length = snprintf(response, sizeof(response), "\x1b[8;%u;%ut",
                              (unsigned)terminal->rows, (unsigned)terminal->columns);
        if (length > 0 && (size_t)length < sizeof(response)) terminal_queue_output(terminal, response);
    } else if (operation == 21) {
        /* window title/iconlabel reports are never answered: the title is
           attacker-controlled output state, so echoing it to the input stream
           is the classic title-report injection primitive (cf. xterm
           allowWindowOps, off by default; kitty does not answer either) */
    } else if (operation == 22) {
        uint16_t target = param_or(terminal, 1, 0);
        uint16_t slot = param_or(terminal, 2, 0);
        if (target <= 2) terminal_push_title(terminal, slot);
    } else if (operation == 23) {
        uint16_t target = param_or(terminal, 1, 0);
        uint16_t slot = param_or(terminal, 2, 0);
        if (target <= 2) terminal_pop_title(terminal, slot);
    }
}

void terminal_execute_csi(TermTerminal *terminal, uint8_t final)
{
    uint16_t first = param_or(terminal, 0, 1);
    switch (final) {
    case 'A':
        if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == ' ') grid_shift_columns(terminal, first, false);
        else cursor_up(terminal, first);
        break;
    case 'B': cursor_down(terminal, first); break;
    case 'C': cursor_forward(terminal, first); break;
    case 'D': cursor_back(terminal, first); break;
    case 'E':
        cursor_down(terminal, first);
        terminal_carriage_return(terminal);
        break;
    case 'F':
        cursor_up(terminal, first);
        terminal_carriage_return(terminal);
        break;
    case 'G':
    case '`':
        cursor_set_column_absolute(terminal, first);
        break;
    case 'H':
    case 'f': {
        if (terminal->parser.private_marker == '>') {
            if (terminal->parser.param_count == 0) {
                for (unsigned category = 0; category < 8u; category++) terminal->format_key_modes[category] = 0;
            } else {
                unsigned category = param_raw(terminal, 0);
                uint16_t value = 0;
                if (valid_key_category(category)) {
                    terminal->format_key_modes[category] = param_value(terminal, 1, &value) && value != 0 ? 1 : 0;
                }
            }
            break;
        }
        uint16_t row = param_or(terminal, 0, 1);
        uint16_t column = param_or(terminal, 1, 1);
        terminal->cursor.row = row == 0 ? 0 : (uint16_t)(row - 1);
        terminal->cursor.column = column == 0 ? 0 : (uint16_t)(column - 1);
        if ((terminal->modes & TERM_MODE_ORIGIN) != 0) {
            uint32_t origin_row = (uint32_t)terminal->scroll_top + terminal->cursor.row;
            terminal->cursor.row = origin_row > terminal->scroll_bottom ? terminal->scroll_bottom : (uint16_t)origin_row;
            if ((terminal->modes & TERM_MODE_LEFT_RIGHT_MARGINS) != 0) {
                uint32_t origin_column = (uint32_t)terminal->left_margin + terminal->cursor.column;
                terminal->cursor.column = origin_column > terminal->right_margin ? terminal->right_margin : (uint16_t)origin_column;
            }
        } else if (terminal->cursor.row >= terminal->rows) terminal->cursor.row = (uint16_t)(terminal->rows - 1);
        if (terminal->cursor.column >= terminal->columns) terminal->cursor.column = (uint16_t)(terminal->columns - 1);
        terminal->wrap_pending = false;
        terminal->events |= TERM_EVENT_CURSOR_CHANGED;
        break;
    }
    case 'I': {
        for (uint16_t i = 0; i < first; i++) terminal_tab(terminal);
        break;
    }
    case 'Z': {
        uint16_t amount = first;
        for (uint16_t i = 0; i < amount; i++) {
            uint16_t column = terminal->cursor.column;
            uint16_t target = 0;
            for (uint16_t candidate = 0; candidate < column; candidate++) {
                if (terminal_tab_stop_get(terminal, candidate)) target = candidate;
            }
            if ((terminal->modes & (TERM_MODE_ORIGIN | TERM_MODE_LEFT_RIGHT_MARGINS)) ==
                (TERM_MODE_ORIGIN | TERM_MODE_LEFT_RIGHT_MARGINS) && target < terminal->left_margin) {
                target = terminal->left_margin;
            }
            terminal->cursor.column = target;
            terminal->wrap_pending = false;
        }
        terminal->events |= TERM_EVENT_CURSOR_CHANGED;
        break;
    }
    case 'g':
        if (terminal->parser.private_marker == '>') {
            for (unsigned index = 0; index < terminal->parser.param_count; index++) {
                queue_format_key_report(terminal, param_raw(terminal, index));
            }
        } else if (param_or(terminal, 0, 0) == 0) {
            terminal_tab_stop_set(terminal, terminal->cursor.column, false);
        } else if (param_or(terminal, 0, 0) == 3) {
            memset(terminal->tab_stops, 0, sizeof(terminal->tab_stops));
        }
        break;
    case 'J':
        if (terminal->parser.private_marker == '?') selective_erase_display(terminal, param_or(terminal, 0, 0));
        else erase_display(terminal, param_or(terminal, 0, 0));
        break;
    case 'K':
        if (terminal->parser.private_marker == '?') selective_erase_line(terminal, param_or(terminal, 0, 0));
        else erase_line(terminal, param_or(terminal, 0, 0));
        break;
    case 'L': grid_insert_lines(terminal, first); break;
    case 'M': grid_delete_lines(terminal, first); break;
    case 'P':
        if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == '#') palette_stack_push(terminal);
        else grid_delete_cells(terminal, first);
        break;
    case 'Q':
        if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == '#') palette_stack_pop(terminal);
        break;
    case 'R':
        if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == '#') palette_stack_report(terminal);
        break;
    case 'S': grid_scroll_up(terminal, first); break;
    case 'T': grid_scroll_down(terminal, first); break;
    case 'X': grid_erase_cells(terminal, first); break;
    case '@':
        if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == ' ') grid_shift_columns(terminal, first, true);
        else grid_insert_cells(terminal, first);
        break;
    case 'h':
    case 'l': {
        bool enabled = final == 'h';
        if (terminal->parser.private_marker == '?') {
            set_private_mode(terminal, enabled);
        } else if (terminal->parser.private_marker == 0) {
            unsigned count = terminal->parser.param_count == 0 ? 1u : terminal->parser.param_count;
            for (unsigned index = 0; index < count; index++) {
                switch (param_raw(terminal, index)) {
                case 2: change_mode(terminal, TERM_MODE_KEYBOARD_LOCKED, enabled); break;
                case 4: change_mode(terminal, TERM_MODE_INSERT, enabled); break;
                case 20: change_mode(terminal, TERM_MODE_AUTOMATIC_NEWLINE, enabled); break;
                default: break;
                }
            }
        }
        break;
    }
    case 'm':
        if (terminal->parser.private_marker == '>') {
            if (terminal->parser.param_count == 0) {
                reset_key_modifier_state(terminal);
            } else {
                unsigned category = param_raw(terminal, 0);
                uint16_t value = 0;
                bool has_value = param_value(terminal, 1, &value);
                uint8_t ignore = 0;
                const TermCsiParam *encoding = param_at(terminal, 1);
                if (encoding != NULL && encoding->sub_count > 1 && encoding->sub_present[0] &&
                    encoding->sub[0] <= 15u) {
                    ignore = (uint8_t)encoding->sub[0];
                }
                set_modify_key_mode(terminal, category, has_value, value, ignore);
            }
        } else if (terminal->parser.private_marker == '?') {
            for (unsigned index = 0; index < terminal->parser.param_count; index++) {
                queue_modify_key_report(terminal, param_raw(terminal, index));
            }
        } else {
            apply_sgr(terminal);
        }
        break;
    case 'r':
        if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == '$') {
            TermRect rect;
            if (parse_rectangle(terminal, 0, &rect)) rectangle_change_attributes(terminal, &rect, false);
        } else if (terminal->parser.private_marker == '?') {
            restore_private_modes(terminal);
        } else {
            uint16_t top = param_or(terminal, 0, 1);
            uint16_t bottom = param_or(terminal, 1, terminal->rows);
            if (top < bottom && bottom <= terminal->rows) {
                terminal->scroll_top = (uint16_t)(top - 1);
                terminal->scroll_bottom = (uint16_t)(bottom - 1);
                terminal->cursor = home_position(terminal);
                terminal->wrap_pending = false;
            }
        }
        break;
    case 's':
        if (terminal->parser.private_marker == '?') {
            save_private_modes(terminal);
        } else if ((terminal->modes & TERM_MODE_LEFT_RIGHT_MARGINS) != 0) {
            uint16_t left = param_or(terminal, 0, 1);
            uint16_t right = param_or(terminal, 1, terminal->columns);
            if (right > terminal->columns || right == 0) right = terminal->columns;
            if (right > left) {
                terminal->left_margin = (uint16_t)(left == 0 ? 0 : left - 1u);
                terminal->right_margin = (uint16_t)(right - 1u);
                terminal->cursor = home_position(terminal);
                terminal->wrap_pending = false;
                terminal->events |= TERM_EVENT_CURSOR_CHANGED;
            }
        } else if (terminal->parser.param_count == 0) {
            terminal_save_cursor(terminal);
        }
        break;
    case 'u':
        if (terminal->parser.private_marker == '>' || terminal->parser.private_marker == '<' ||
            terminal->parser.private_marker == '=' || terminal->parser.private_marker == '?') {
            kitty_keyboard_control(terminal);
        } else {
            terminal_restore_cursor(terminal);
        }
        break;
    case 'a':
        cursor_forward(terminal, first);
        break;
    case 'd':
        cursor_set_row_absolute(terminal, first);
        break;
    case 'e':
        if (terminal->parser.private_marker == '>') {
            if (terminal->parser.param_count == 0) {
                terminal->margin_options = 7;
            } else {
                for (unsigned index = 0; index < terminal->parser.param_count; index++) {
                    uint16_t value = param_raw(terminal, index);
                    if (value == 0) terminal->margin_options = 0;
                    else terminal->margin_options |= (uint8_t)(value & 7u);
                }
            }
        } else if (terminal->parser.private_marker == '?') {
            char response[32];
            int length = snprintf(response, sizeof(response), "\x1b[>0;%ue", terminal->margin_options);
            if (length > 0) terminal_queue_output(terminal, response);
        } else {
            cursor_down(terminal, first);
        }
        break;
    case 'b':
        repeat_last_graphic(terminal, first);
        break;
    case 'c':
        if (terminal->parser.private_marker == '>') {
            terminal_queue_output(terminal, "\x1b[>1;1;0c");
        } else if (terminal->parser.private_marker == '=') {
            terminal_queue_output(terminal, "\x1bP!|00000000\x1b\\");
        } else if (terminal->parser.private_marker == 0 && param_or(terminal, 0, 0) == 0) {
            terminal_queue_output(terminal, "\x1b[?62;6;21;22;28c");
        }
        break;
    case 'q':
        if (terminal->parser.private_marker == '>') {
            /* XTVERSION */
            terminal_queue_output(terminal, "\x1bP>|niatemu 1.0\x1b\\");
            break;
        }
        if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == ' ') {
            uint16_t style = param_or(terminal, 0, 0);
            if (style == 3 || style == 4) terminal->cursor_style = TERM_CURSOR_UNDERLINE;
            else if (style == 5 || style == 6) terminal->cursor_style = TERM_CURSOR_BAR;
            else terminal->cursor_style = TERM_CURSOR_BLOCK;
            terminal->cursor_blink = style == 0 || style == 1 || style == 3 || style == 5;
            terminal->events |= TERM_EVENT_CURSOR_CHANGED;
        } else if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == '"') {
            uint16_t protection = param_or(terminal, 0, 0);
            if (protection == 1) terminal->pen.attrs |= TERM_ATTR_PROTECTED;
            else terminal->pen.attrs &= (uint16_t)~TERM_ATTR_PROTECTED;
        } else if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == '#') {
            pop_sgr(terminal);
        }
        break;
    case '{':
        if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == '#') {
            push_sgr(terminal);
        } else if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == '$') {
            TermRect rect;
            if (parse_rectangle(terminal, 0, &rect)) rectangle_fill(terminal, &rect, ' ', true);
        }
        break;
    case '}':
        if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == '\'') {
            grid_shift_columns_at(terminal, first, false, terminal->cursor.column);
        } else if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == '#') {
            pop_sgr(terminal);
        }
        break;
    case '~':
        if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == '\'') {
            grid_shift_columns_at(terminal, first, true, terminal->cursor.column);
        }
        break;
    case 't':
        if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == '$') {
            TermRect rect;
            if (parse_rectangle(terminal, 0, &rect)) rectangle_change_attributes(terminal, &rect, true);
        } else if (terminal->parser.private_marker == 0 && terminal->parser.intermediate_count == 0) {
            terminal_execute_window_report(terminal);
        }
        break;
    case 'v':
        if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == '$') {
            TermRect rect;
            if (parse_rectangle(terminal, 0, &rect)) rectangle_copy(terminal, &rect);
        } else if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == '"') {
            char response[64];
            int length = snprintf(response, sizeof(response), "\x1b[%u;%u;0;0;0\"w",
                                  (unsigned)terminal->rows, (unsigned)terminal->columns);
            if (length > 0 && (size_t)length < sizeof(response)) terminal_queue_output(terminal, response);
        }
        break;
    case 'x':
        if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == '$') {
            TermRect rect;
            uint32_t scalar = param_or(terminal, 0, ' ');
            if (parse_rectangle(terminal, 1, &rect)) rectangle_fill(terminal, &rect, scalar, false);
        } else if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == '*') {
            terminal->decsace = (uint8_t)param_or(terminal, 0, 0);
        } else if (terminal->parser.intermediate_count == 0 && param_or(terminal, 0, 0) <= 1) {
            char response[64];
            int length = snprintf(response, sizeof(response), "\x1b[%u;1;1;1;1;1;0x",
                                  (unsigned)(param_or(terminal, 0, 0) + 2u));
            if (length > 0 && (size_t)length < sizeof(response)) terminal_queue_output(terminal, response);
        }
        break;
    case 'z':
        if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == '$') {
            TermRect rect;
            if (parse_rectangle(terminal, 0, &rect)) rectangle_fill(terminal, &rect, ' ', false);
        }
        break;
    case '|':
        if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == '#') {
            report_rectangle_sgr(terminal);
        } else if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == '$') {
            uint16_t requested = param_or(terminal, 0, 0);
            if (requested == 0 || requested == 80 || requested == 132) {
                uint16_t target = requested == 132 ? 132u : 80u;
                if (target > terminal->cap_columns) target = terminal->cap_columns;
                if (terminal->cursor.column >= target) terminal->cursor.column = (uint16_t)(target - 1u);
                if (target != terminal->columns && term_resize(terminal, target, terminal->rows)) {
                    terminal->events |= TERM_EVENT_SIZE_CHANGED;
                }
                change_mode(terminal, TERM_MODE_132_COLUMNS, target == 132u);
            }
        }
        break;
    case 'y':
        if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == '#') {
            terminal->checksum_mode = (uint8_t)(param_or(terminal, 0, 0) & 0x1fu);
        } else if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == '*') {
            report_rectangle_checksum(terminal);
        }
        break;
    case 'w':
        if (terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == '$' &&
            param_or(terminal, 0, 0) == 2) {
            char response[1024];
            size_t used = 0;
            int length = snprintf(response, sizeof(response), "\x1bP2$u");
            if (length > 0) used = (size_t)length;
            bool first_stop = true;
            for (uint16_t column = 0; column < terminal->columns && used + 8u < sizeof(response); column++) {
                if (!terminal_tab_stop_get(terminal, column)) continue;
                length = snprintf(response + used, sizeof(response) - used, "%s%u",
                                  first_stop ? "" : "/", (unsigned)column + 1u);
                if (length <= 0) break;
                used += (size_t)length;
                first_stop = false;
            }
            if (used + 3u < sizeof(response)) {
                memcpy(response + used, "\x1b\\", 2);
                used += 2u;
                response[used] = '\0';
                terminal_queue_output(terminal, response);
            }
        }
        break;
    case 'p':
        if (terminal->parser.private_marker == '?' &&
            terminal->parser.intermediate_count == 1 && terminal->parser.intermediate[0] == '$') {
            report_private_mode_state(terminal);
        }
        break;
    case 'n':
        if (terminal->parser.private_marker == '>') {
            unsigned category = terminal->parser.param_count == 0 ? 2u : param_raw(terminal, 0);
            if (valid_key_category(category)) {
                terminal->modify_key_modes[category] = -1;
                terminal->modify_key_ignore[category] = 0;
            }
        } else if (terminal->parser.private_marker == '?' && param_or(terminal, 0, 0) == 996) {
            terminal_queue_output(terminal, terminal->color_scheme_dark ? "[?997;1n" : "[?997;2n");
        } else if (param_or(terminal, 0, 0) == 5) {
            terminal_queue_output(terminal, "\x1b[0n");
        } else if (param_or(terminal, 0, 0) == 6) {
            char response[32];
            int length = snprintf(response, sizeof(response), "\x1b[%u;%uR",
                                  (unsigned)terminal->cursor.row + 1u,
                                  (unsigned)terminal->cursor.column + 1u);
            if (length > 0 && (size_t)length < sizeof(response)) {
                terminal_queue_output(terminal, response);
            }
        }
        break;
    default:
        break;
    }
}



static bool dcs_equals(const uint8_t *bytes, size_t length, const char *text)
{
    size_t text_length = strlen(text);
    return length == text_length && memcmp(bytes, text, text_length) == 0;
}

static void append_sgr_color(char *output, size_t capacity, bool foreground, TermColor color)
{
    size_t used = strlen(output);
    if (color.kind == TERM_COLOR_INDEXED) {
        if (color.index < 8) {
            snprintf(output + used, capacity - used, ";%u", (unsigned)((foreground ? 30 : 40) + color.index));
        } else if (color.index < 16) {
            snprintf(output + used, capacity - used, ";%u", (unsigned)((foreground ? 90 : 100) + color.index - 8));
        } else {
            snprintf(output + used, capacity - used, ";%u:5:%u", foreground ? 38u : 48u, color.index);
        }
    } else if (color.kind == TERM_COLOR_RGB) {
        snprintf(output + used, capacity - used, ";%u:2::%u:%u:%u", foreground ? 38u : 48u,
                 color.r, color.g, color.b);
    }
}

static void format_sgr_reply(TermTerminal *terminal, char *output, size_t capacity)
{
    snprintf(output, capacity, "0");
    uint16_t attrs = terminal->pen.attrs;
    if ((attrs & TERM_ATTR_BOLD) != 0) strncat(output, ";1", capacity - strlen(output) - 1);
    if ((attrs & TERM_ATTR_UNDERLINE) != 0) strncat(output, ";4", capacity - strlen(output) - 1);
    if ((attrs & TERM_ATTR_BLINK) != 0) strncat(output, ";5", capacity - strlen(output) - 1);
    if ((attrs & TERM_ATTR_INVERSE) != 0) strncat(output, ";7", capacity - strlen(output) - 1);
    if ((attrs & TERM_ATTR_CONCEAL) != 0) strncat(output, ";8", capacity - strlen(output) - 1);
    if ((attrs & TERM_ATTR_FAINT) != 0) strncat(output, ";2", capacity - strlen(output) - 1);
    if ((attrs & TERM_ATTR_ITALIC) != 0) strncat(output, ";3", capacity - strlen(output) - 1);
    if ((attrs & TERM_ATTR_STRIKE) != 0) strncat(output, ";9", capacity - strlen(output) - 1);
    if ((attrs & TERM_ATTR_UNDERLINE_DOUBLE) != 0) strncat(output, ";21", capacity - strlen(output) - 1);
    append_sgr_color(output, capacity, true, term_color_unpack(terminal->pen.foreground));
    append_sgr_color(output, capacity, false, term_color_unpack(terminal->pen.background));
    strncat(output, "m", capacity - strlen(output) - 1);
}

static void queue_dcsqss_reply(TermTerminal *terminal, bool valid, const char *payload)
{
    char response[384];
    int length = snprintf(response, sizeof(response), "\x1bP%c$r%s\x1b\\", valid ? '1' : '0', valid ? payload : "");
    if (length > 0 && (size_t)length < sizeof(response)) {
        terminal_queue_output(terminal, response);
    }
}

static size_t hex_decode_name(const uint8_t *bytes, size_t length, char *output, size_t capacity)
{
    size_t out = 0;
    for (size_t i = 0; i + 1 < length && out + 1 < capacity; i += 2) {
        unsigned hi = 0, lo = 0;
        uint8_t a = bytes[i], b = bytes[i + 1];
        if (a >= '0' && a <= '9') hi = (unsigned)(a - '0');
        else if (a >= 'a' && a <= 'f') hi = (unsigned)(a - 'a') + 10u;
        else if (a >= 'A' && a <= 'F') hi = (unsigned)(a - 'A') + 10u;
        else break;
        if (b >= '0' && b <= '9') lo = (unsigned)(b - '0');
        else if (b >= 'a' && b <= 'f') lo = (unsigned)(b - 'a') + 10u;
        else if (b >= 'A' && b <= 'F') lo = (unsigned)(b - 'A') + 10u;
        else break;
        output[out++] = (char)((hi << 4) | lo);
    }
    output[out] = '\0';
    return out;
}

static void hex_encode_text(const char *text, char *output, size_t capacity)
{
    size_t out = 0;
    for (size_t i = 0; text[i] != '\0' && out + 2 < capacity; i++) {
        snprintf(output + out, capacity - out, "%02x", (unsigned)(uint8_t)text[i]);
        out += 2;
    }
    output[out] = '\0';
}

/* XTGETTCAP: DCS + q hexname ST queries a terminfo-style capability.
   Replies DCS 1 + r hexname=hexvalue ST for known capabilities,
   DCS 0 + r hexname ST for unknown ones. */
static void terminal_execute_gettcap(TermTerminal *terminal, const uint8_t *bytes, size_t length)
{
    char name[64];
    hex_decode_name(bytes, length, name, sizeof(name));
    const char *value = NULL;
    if (strcmp(name, "TN") == 0) {
        value = "niatemu";
    } else if (strcmp(name, "Co") == 0 || strcmp(name, "colors") == 0) {
        value = "16777216";
    } else if (strcmp(name, "RGB") == 0) {
        value = "8/8/8";
    } else if (strcmp(name, "name") == 0) {
        value = "niatemu";
    } else if (strcmp(name, "TS") == 0) {
        value = "";
    } else if (strcmp(name, "Su") == 0) {
        value = "1";
    }
    char encoded_name[128];
    hex_encode_text(name, encoded_name, sizeof(encoded_name));
    char response[512];
    if (value != NULL) {
        char encoded_value[256];
        hex_encode_text(value, encoded_value, sizeof(encoded_value));
        int len = snprintf(response, sizeof(response), "\x1bP1+r%s=%s\x1b\\", encoded_name, encoded_value);
        if (len > 0 && (size_t)len < sizeof(response)) {
            terminal_queue_output(terminal, response);
        }
    } else {
        int len = snprintf(response, sizeof(response), "\x1bP0+r%s\x1b\\", encoded_name);
        if (len > 0 && (size_t)len < sizeof(response)) {
            terminal_queue_output(terminal, response);
        }
    }
}

void terminal_execute_dcs(TermTerminal *terminal, const uint8_t *bytes, size_t length, bool truncated)
{
    if (terminal == NULL || bytes == NULL || truncated || length < 2 || bytes[1] != 'q' ||
        (bytes[0] != '$' && bytes[0] != '+')) {
        return;
    }
    if (bytes[0] == '+') {
        terminal_execute_gettcap(terminal, bytes + 2, length - 2);
        return;
    }
    const uint8_t *query = bytes + 2;
    size_t query_length = length - 2;
    char payload[256];
    bool valid = true;

    if (dcs_equals(query, query_length, "\"q")) {
        snprintf(payload, sizeof(payload), "%u\"q", (terminal->pen.attrs & TERM_ATTR_PROTECTED) != 0 ? 1u : 0u);
    } else if (dcs_equals(query, query_length, "r")) {
        snprintf(payload, sizeof(payload), "%u;%ur", terminal->scroll_top + 1u, terminal->scroll_bottom + 1u);
    } else if (dcs_equals(query, query_length, "s")) {
        snprintf(payload, sizeof(payload), "%u;%us", terminal->left_margin + 1u, terminal->right_margin + 1u);
    } else if (dcs_equals(query, query_length, "m")) {
        format_sgr_reply(terminal, payload, sizeof(payload));
    } else if (dcs_equals(query, query_length, " q")) {
        unsigned style = terminal->cursor_style == TERM_CURSOR_UNDERLINE ? (terminal->cursor_blink ? 3u : 4u) :
                         terminal->cursor_style == TERM_CURSOR_BAR ? (terminal->cursor_blink ? 5u : 6u) :
                         (terminal->cursor_blink ? 1u : 2u);
        snprintf(payload, sizeof(payload), "%u q", style);
    } else if (dcs_equals(query, query_length, "t")) {
        snprintf(payload, sizeof(payload), "%ut", terminal->rows);
    } else if (dcs_equals(query, query_length, "*x")) {
        snprintf(payload, sizeof(payload), "%u*x", terminal->decsace);
    } else if (dcs_equals(query, query_length, "*|")) {
        snprintf(payload, sizeof(payload), "%u*|", terminal->rows);
    } else if (query_length >= 3 && query[0] == '>' && query[1] >= '0' && query[1] <= '7' &&
               (query[2] == 'm' || query[2] == 'f') && query_length == 3) {
        unsigned category = (unsigned)(query[1] - '0');
        if (query[2] == 'm') {
            int mode = terminal->modify_key_modes[category];
            unsigned ignore = terminal->modify_key_ignore[category];
            if (ignore != 0) snprintf(payload, sizeof(payload), ">%u;%d:%um", category, mode, ignore);
            else snprintf(payload, sizeof(payload), ">%u;%dm", category, mode);
        } else {
            unsigned format = terminal->format_key_modes[category];
            if (format == 0) snprintf(payload, sizeof(payload), ">%uf", category);
            else snprintf(payload, sizeof(payload), ">%u;%uf", category, format);
        }
    } else {
        valid = false;
        payload[0] = '\0';
    }
    queue_dcsqss_reply(terminal, valid, payload);
}


static bool valid_hyperlink_uri(const uint8_t *bytes, size_t length)
{
    if (length == 0 || length >= TERM_HYPERLINK_CAPACITY) {
        return false;
    }
    bool scheme_valid = (length > 7 && memcmp(bytes, "http://", 7) == 0) ||
                        (length > 8 && memcmp(bytes, "https://", 8) == 0);
    if (!scheme_valid) {
        return false;
    }
    for (size_t i = 0; i < length; i++) {
        if (bytes[i] <= 0x20 || bytes[i] == 0x7f) {
            return false;
        }
    }
    return true;
}


static uint16_t terminal_hyperlink_intern(TermTerminal *terminal, const uint8_t *bytes, size_t length)
{
    uint16_t empty = 0;
    for (uint16_t i = 0; i < TERM_HYPERLINK_POOL_SIZE; i++) {
        TermHyperlinkEntry *entry = &terminal->hyperlinks[i];
        if (entry->references != 0 && entry->length == length &&
            memcmp(entry->uri, bytes, length) == 0) {
            return (uint16_t)(i + 1u);
        }
        if (empty == 0 && entry->references == 0) {
            empty = (uint16_t)(i + 1u);
        }
    }
    if (empty == 0) {
        return 0;
    }
    TermHyperlinkEntry *entry = &terminal->hyperlinks[empty - 1u];
    memcpy(entry->uri, bytes, length);
    entry->uri[length] = '\0';
    entry->length = (uint8_t)length;
    return empty;
}

static void terminal_set_pen_hyperlink(TermTerminal *terminal, const uint8_t *bytes, size_t length)
{
    uint16_t hyperlink = 0;
    if (length != 0 && valid_hyperlink_uri(bytes, length)) {
        hyperlink = terminal_hyperlink_intern(terminal, bytes, length);
    }
    if (hyperlink != 0) {
        terminal_hyperlink_ref(terminal, hyperlink);
    }
    uint16_t old = terminal->pen.hyperlink;
    terminal->pen.hyperlink = hyperlink;
    terminal_hyperlink_unref(terminal, old);
}

static void sanitize_osc_text(const uint8_t *bytes, size_t length, char destination[TERM_TITLE_CAPACITY])
{
    size_t used = 0;
    TermUtf8Decoder decoder;
    term_utf8_reset(&decoder);
    for (size_t i = 0; i < length && used + 4 < TERM_TITLE_CAPACITY; i++) {
        uint8_t byte = bytes[i];
        if (byte < 0x20 || byte == 0x7f) {
            continue;
        }
        if (byte < 0x80 && decoder.needed == 0) {
            destination[used++] = (char)byte;
            continue;
        }
        uint32_t scalar = 0;
        TermUtf8Result result = term_utf8_feed(&decoder, byte, &scalar);
        if (result == TERM_UTF8_SCALAR || result == TERM_UTF8_INVALID) {
            uint8_t encoded[4];
            size_t encoded_length = term_utf8_encode(scalar, encoded);
            if (used + encoded_length < TERM_TITLE_CAPACITY) {
                memcpy(destination + used, encoded, encoded_length);
                used += encoded_length;
            }
        }
    }
    destination[used] = '\0';
}

static int base64_value(uint8_t byte)
{
    if (byte >= 'A' && byte <= 'Z') return byte - 'A';
    if (byte >= 'a' && byte <= 'z') return byte - 'a' + 26;
    if (byte >= '0' && byte <= '9') return byte - '0' + 52;
    if (byte == '+') return 62;
    if (byte == '/') return 63;
    return -1;
}

static bool decode_base64_strict(const uint8_t *input, size_t length,
                                 char *output, size_t capacity, uint16_t *output_length)
{
    if (length % 4u != 0 || capacity == 0) return false;
    size_t out = 0;
    for (size_t group = 0; group < length; group += 4u) {
        unsigned padding = 0;
        if (input[group + 2u] == '=') padding++;
        if (input[group + 3u] == '=') padding++;
        if (padding != 0 && group + 4u != length) return false;
        if (input[group + 2u] == '=' && input[group + 3u] != '=') return false;
        int value[4] = {0, 0, 0, 0};
        for (size_t i = 0; i < 4u - padding; i++) {
            value[i] = base64_value(input[group + i]);
            if (value[i] < 0) return false;
        }
        if (padding == 1 && (value[2] & 0x03) != 0) return false;
        if (padding == 2 && (value[1] & 0x03) != 0) return false;
        if (out + (3u - padding) + 1u > capacity) return false;
        uint32_t triple = ((uint32_t)value[0] << 18) | ((uint32_t)value[1] << 12) |
                          ((uint32_t)value[2] << 6) | (uint32_t)value[3];
        output[out++] = (char)((triple >> 16) & 0xffu);
        if (padding < 2) output[out++] = (char)((triple >> 8) & 0xffu);
        if (padding < 1) output[out++] = (char)(triple & 0xffu);
    }
    output[out] = '\0';
    *output_length = (uint16_t)out;
    return true;
}

static bool valid_clipboard_utf8(const char *bytes, uint16_t length)
{
    TermUtf8Decoder decoder;
    term_utf8_reset(&decoder);
    for (uint16_t i = 0; i < length; i++) {
        uint32_t scalar = 0;
        TermUtf8Result result = term_utf8_feed(&decoder, (uint8_t)bytes[i], &scalar);
        if (result == TERM_UTF8_INVALID || (result == TERM_UTF8_SCALAR && scalar == 0)) return false;
    }
    return decoder.needed == 0;
}

static void terminal_store_osc52(TermTerminal *terminal, const uint8_t *payload, size_t length)
{
    size_t separator = 0;
    while (separator < length && payload[separator] != ';') separator++;
    if (separator == length) return;

    uint8_t targets = 0;
    for (size_t i = 0; i < separator; i++) {
        if (payload[i] == 'c') targets |= TERM_OSC52_TARGET_CLIPBOARD;
        else if (payload[i] == 'p') targets |= TERM_OSC52_TARGET_PRIMARY;
    }
    if (targets == 0) return;

    const uint8_t *encoded = payload + separator + 1;
    size_t encoded_length = length - separator - 1;
    if (encoded_length == 1 && encoded[0] == '?') return;
    char decoded[TERM_OSC52_CAPACITY + 1u];
    uint16_t decoded_length = 0;
    if (!decode_base64_strict(encoded, encoded_length, decoded, sizeof(decoded), &decoded_length) ||
        !valid_clipboard_utf8(decoded, decoded_length)) {
        return;
    }
    memcpy(terminal->osc52_text, decoded, (size_t)decoded_length + 1u);
    terminal->osc52_length = decoded_length;
    terminal->osc52_targets = targets;
    terminal->events |= TERM_EVENT_OSC52;
}

size_t term_working_directory_copy(const TermTerminal *terminal, char *destination, size_t capacity)
{
    if (terminal == NULL || destination == NULL || capacity == 0) return 0;
    size_t length = strlen(terminal->working_directory);
    if (length >= capacity) length = capacity - 1u;
    memcpy(destination, terminal->working_directory, length);
    destination[length] = '\0';
    return length;
}

size_t term_notification_copy_text(const TermTerminal *terminal, char *destination, size_t capacity)
{
    if (terminal == NULL) return 0;
    size_t length = strlen(terminal->notification_text);
    if (destination != NULL && capacity != 0) {
        size_t copy = length;
        if (copy >= capacity) copy = capacity - 1u;
        memcpy(destination, terminal->notification_text, copy);
        destination[copy] = '\0';
    }
    return length;
}

uint8_t term_osc52_targets(const TermTerminal *terminal)
{
    return terminal != NULL ? terminal->osc52_targets : 0;
}

size_t term_osc52_copy_text(const TermTerminal *terminal, char *destination, size_t capacity)
{
    if (terminal == NULL) return 0;
    if (destination != NULL && capacity != 0) {
        size_t amount = terminal->osc52_length < capacity - 1u ? terminal->osc52_length : capacity - 1u;
        memcpy(destination, terminal->osc52_text, amount);
        destination[amount] = '\0';
    }
    return terminal->osc52_length;
}

typedef enum TermOscColorSpec {
    TERM_OSC_COLOR_INVALID = 0,
    TERM_OSC_COLOR_QUERY,
    TERM_OSC_COLOR_RGB_VALUE,
} TermOscColorSpec;

static unsigned hex_digit_value(uint8_t byte)
{
    if (byte >= '0' && byte <= '9') return (unsigned)(byte - '0');
    if (byte >= 'a' && byte <= 'f') return (unsigned)(byte - 'a' + 10);
    if (byte >= 'A' && byte <= 'F') return (unsigned)(byte - 'A' + 10);
    return 16u;
}

static bool parse_hex_color_component(const uint8_t *bytes, size_t length, uint8_t *output)
{
    if (length == 0 || length > 4) return false;
    uint32_t value = 0;
    for (size_t i = 0; i < length; i++) {
        unsigned digit = hex_digit_value(bytes[i]);
        if (digit >= 16u) return false;
        value = value * 16u + digit;
    }
    uint32_t maximum = (1u << (length * 4u)) - 1u;
    *output = (uint8_t)((value * 255u + maximum / 2u) / maximum);
    return true;
}

static TermOscColorSpec parse_osc_color_spec(const uint8_t *bytes, size_t length, uint8_t rgb[3])
{
    if (length == 1 && bytes[0] == '?') return TERM_OSC_COLOR_QUERY;
    if (length >= 6 && memcmp(bytes, "rgb:", 4) == 0) {
        size_t first = 4;
        size_t slash1 = first;
        while (slash1 < length && bytes[slash1] != '/') slash1++;
        if (slash1 == length) return TERM_OSC_COLOR_INVALID;
        size_t slash2 = slash1 + 1;
        while (slash2 < length && bytes[slash2] != '/') slash2++;
        if (slash2 == length) return TERM_OSC_COLOR_INVALID;
        if (!parse_hex_color_component(bytes + first, slash1 - first, &rgb[0]) ||
            !parse_hex_color_component(bytes + slash1 + 1, slash2 - slash1 - 1, &rgb[1]) ||
            !parse_hex_color_component(bytes + slash2 + 1, length - slash2 - 1, &rgb[2])) {
            return TERM_OSC_COLOR_INVALID;
        }
        return TERM_OSC_COLOR_RGB_VALUE;
    }
    if (length >= 4 && bytes[0] == '#' && (length - 1u) % 3u == 0) {
        size_t component_length = (length - 1u) / 3u;
        for (unsigned component = 0; component < 3u; component++) {
            if (!parse_hex_color_component(bytes + 1 + component * component_length,
                                           component_length, &rgb[component])) {
                return TERM_OSC_COLOR_INVALID;
            }
        }
        return TERM_OSC_COLOR_RGB_VALUE;
    }
    return TERM_OSC_COLOR_INVALID;
}

static void terminal_report_palette_color(TermTerminal *terminal, unsigned index)
{
    if (index > 255u) return;
    char response[80];
    const char *terminator = terminal->parser.string_bel_terminated ? "\x07" : "\x1b\\";
    int length = snprintf(response, sizeof(response), "\x1b]4;%u;rgb:%02x/%02x/%02x%s",
                          index,
                          terminal->palette[index][0], terminal->palette[index][1], terminal->palette[index][2],
                          terminator);
    if (length > 0 && (size_t)length < sizeof(response)) terminal_queue_output(terminal, response);
}

static void terminal_report_default_color(TermTerminal *terminal, unsigned command)
{
    const uint8_t *rgb = command == 10 ? terminal->foreground_rgb :
        command == 11 ? terminal->background_rgb : terminal->cursor_rgb;
    char response[64];
    const char *terminator = terminal->parser.string_bel_terminated ? "\x07" : "\x1b\\";
    int length = snprintf(response, sizeof(response), "\x1b]%u;rgb:%02x/%02x/%02x%s",
                          command, rgb[0], rgb[1], rgb[2], terminator);
    if (length > 0 && (size_t)length < sizeof(response)) terminal_queue_output(terminal, response);
}

static void terminal_set_palette_rgb(TermTerminal *terminal, unsigned index, const uint8_t rgb[3])
{
    if (index > 255u) return;
    terminal->palette_modified[index / 32u] |= 1u << (index % 32u);
    if (memcmp(terminal->palette[index], rgb, 3) != 0) {
        memcpy(terminal->palette[index], rgb, 3);
        terminal->events |= TERM_EVENT_COLOR_CHANGED;
    }
}

static void terminal_set_default_rgb(TermTerminal *terminal, unsigned command, const uint8_t rgb[3])
{
    uint8_t *destination = command == 10 ? terminal->foreground_rgb :
        command == 11 ? terminal->background_rgb : terminal->cursor_rgb;
    if (command == 10) terminal->foreground_modified = true;
    if (command == 11) terminal->background_modified = true;
    if (command == 12) terminal->cursor_modified = true;
    if (memcmp(destination, rgb, 3) != 0) {
        memcpy(destination, rgb, 3);
        terminal->events |= TERM_EVENT_COLOR_CHANGED;
    }
}

static void terminal_execute_osc_palette(TermTerminal *terminal, const uint8_t *payload, size_t length)
{
    size_t position = 0;
    while (position < length) {
        unsigned index = 0;
        size_t digits = 0;
        while (position + digits < length && payload[position + digits] >= '0' && payload[position + digits] <= '9') {
            index = index * 10u + (unsigned)(payload[position + digits] - '0');
            digits++;
            if (index > 255u) return;
        }
        if (digits == 0) return;
        position += digits;
        if (position >= length || payload[position] != ';') return;
        position++;
        size_t end = position;
        while (end < length && payload[end] != ';') end++;
        uint8_t rgb[3];
        TermOscColorSpec spec = parse_osc_color_spec(payload + position, end - position, rgb);
        if (spec == TERM_OSC_COLOR_QUERY) terminal_report_palette_color(terminal, index);
        else if (spec == TERM_OSC_COLOR_RGB_VALUE) terminal_set_palette_rgb(terminal, index, rgb);
        position = end + (end < length ? 1u : 0u);
    }
}

static void terminal_execute_osc_default_color(TermTerminal *terminal, unsigned command,
                                               const uint8_t *payload, size_t length)
{
    size_t end = 0;
    while (end < length && payload[end] != ';') end++;
    uint8_t rgb[3];
    TermOscColorSpec spec = parse_osc_color_spec(payload, end, rgb);
    if (spec == TERM_OSC_COLOR_QUERY) terminal_report_default_color(terminal, command);
    else if (spec == TERM_OSC_COLOR_RGB_VALUE) terminal_set_default_rgb(terminal, command, rgb);
}

static void terminal_reset_palette_entries(TermTerminal *terminal, const uint8_t *payload, size_t length)
{
    bool changed = false;
    if (length == 0) {
        changed = memcmp(terminal->palette, terminal->base_palette, sizeof(terminal->palette)) != 0;
        memcpy(terminal->palette, terminal->base_palette, sizeof(terminal->palette));
        memset(terminal->palette_modified, 0, sizeof(terminal->palette_modified));
    } else {
        size_t position = 0;
        while (position < length) {
            unsigned index = 0;
            size_t digits = 0;
            while (position + digits < length && payload[position + digits] >= '0' && payload[position + digits] <= '9') {
                index = index * 10u + (unsigned)(payload[position + digits] - '0');
                digits++;
                if (index > 255u) break;
            }
            if (digits == 0) return;
            position += digits;
            if (position < length && payload[position] == ';') position++;
            if (index <= 255u) {
                terminal->palette_modified[index / 32u] &= ~(1u << (index % 32u));
                if (memcmp(terminal->palette[index], terminal->base_palette[index], 3) != 0) {
                    memcpy(terminal->palette[index], terminal->base_palette[index], 3);
                    changed = true;
                }
            }
        }
    }
    if (changed) terminal->events |= TERM_EVENT_COLOR_CHANGED;
}

static void terminal_store_osc7_directory(TermTerminal *terminal, const uint8_t *payload, size_t length)
{
    const char prefix[] = "file://";
    if (length <= sizeof(prefix) - 1u || memcmp(payload, prefix, sizeof(prefix) - 1u) != 0) return;
    size_t position = sizeof(prefix) - 1u;
    size_t host_start = position;
    while (position < length && payload[position] != '/') position++;
    size_t host_length = position - host_start;
    if (host_length != 0 &&
        (host_length != 9 || memcmp(payload + host_start, "localhost", 9) != 0)) return;
    if (position >= length) return;
    char decoded[1024];
    size_t used = 0;
    while (position < length && used + 1u < sizeof(decoded)) {
        uint8_t byte = payload[position++];
        if (byte == '%' && position + 1u < length) {
            unsigned value = 0;
            bool valid = true;
            for (unsigned digit_index = 0; digit_index < 2; digit_index++) {
                uint8_t digit = payload[position + digit_index];
                unsigned nibble;
                if (digit >= '0' && digit <= '9') nibble = (unsigned)(digit - '0');
                else if (digit >= 'a' && digit <= 'f') nibble = (unsigned)(digit - 'a' + 10);
                else if (digit >= 'A' && digit <= 'F') nibble = (unsigned)(digit - 'A' + 10);
                else {
                    valid = false;
                    break;
                }
                value = value * 16u + nibble;
            }
            if (!valid) {
                decoded[used++] = (char)byte;
                continue;
            }
            position += 2;
            byte = (uint8_t)value;
        }
        if (byte < 0x20 || byte == 0x7f) continue;
        decoded[used++] = (char)byte;
    }
    decoded[used] = '\0';
    memcpy(terminal->working_directory, decoded, used + 1u);
}

void terminal_execute_osc(TermTerminal *terminal, const uint8_t *bytes, size_t length, bool truncated)
{
    if (truncated || length == 0) {
        return;
    }
    size_t separator = 0;
    while (separator < length && bytes[separator] != ';') {
        separator++;
    }
    if (separator == length || separator == 0 || separator + 1 > length) {
        return;
    }
    unsigned command = 0;
    for (size_t i = 0; i < separator; i++) {
        if (bytes[i] < '0' || bytes[i] > '9') {
            return;
        }
        command = command * 10u + (unsigned)(bytes[i] - '0');
        if (command > 9999u) {
            return;
        }
    }
    if (command == 1337) {
        const uint8_t *payload = bytes + separator + 1;
        size_t payload_length = length - separator - 1;
        size_t colon = 0;
        while (colon < payload_length && payload[colon] != ':') colon++;
        if (colon == payload_length || colon < 5u || memcmp(payload, "File=", 5) != 0) return;
        const uint8_t *data = payload + colon + 1;
        size_t data_length = payload_length - colon - 1u;
        if (data_length == 0 || data_length > TERM_STRING_CAPACITY) return;
        terminal->sixel_id_counter++;
        uint32_t image_id = 0xfe000000u + (terminal->sixel_id_counter & 0x00ffffffu);
        term_image_payload_release(terminal);
        terminal->image_event_buffer = malloc(data_length + 1u);
        if (terminal->image_event_buffer == NULL) return;
        memcpy(terminal->image_event_buffer, data, data_length);
        terminal->image_event_buffer[data_length] = '\0';
        terminal->image_event_length = data_length;
        terminal->image_event_id = image_id;
        terminal->image_event_direct = true;
        terminal->image_event_sixel = false;
        (void)terminal_place_image(terminal, image_id, 0, 0);
        terminal->events |= TERM_EVENT_IMAGE;
        return;
    }
    if (command == 0 || command == 2) {
        sanitize_osc_text(bytes + separator + 1, length - separator - 1, terminal->title);
        terminal->events |= TERM_EVENT_TITLE_CHANGED;
    } else if (command == 4) {
        terminal_execute_osc_palette(terminal, bytes + separator + 1, length - separator - 1);
    } else if (command == 10 || command == 11 || command == 12) {
        terminal_execute_osc_default_color(terminal, command, bytes + separator + 1, length - separator - 1);
    } else if (command == 104) {
        terminal_reset_palette_entries(terminal, bytes + separator + 1, length - separator - 1);
    } else if (command == 110 || command == 111 || command == 112) {
        if (command == 110) {
            if (memcmp(terminal->foreground_rgb, terminal->base_foreground_rgb, 3) != 0) {
                memcpy(terminal->foreground_rgb, terminal->base_foreground_rgb, 3);
                terminal->events |= TERM_EVENT_COLOR_CHANGED;
            }
        } else if (command == 111) {
            if (memcmp(terminal->background_rgb, terminal->base_background_rgb, 3) != 0) {
                memcpy(terminal->background_rgb, terminal->base_background_rgb, 3);
                terminal->events |= TERM_EVENT_COLOR_CHANGED;
            }
        } else if (memcmp(terminal->cursor_rgb, terminal->base_cursor_rgb, 3) != 0) {
            memcpy(terminal->cursor_rgb, terminal->base_cursor_rgb, 3);
            terminal->events |= TERM_EVENT_COLOR_CHANGED;
        }
    } else if (command == 133) {
        const uint8_t *payload = bytes + separator + 1;
        size_t payload_length = length - separator - 1;
        if (payload_length != 0 && payload[0] == 'A') {
            uint32_t logical_row = terminal_logical_cursor_row(terminal);
            if (terminal->prompt_mark_count < 256u &&
                (terminal->prompt_mark_count == 0 ||
                 terminal->prompt_marks[terminal->prompt_mark_count - 1u] != logical_row)) {
                terminal->prompt_marks[terminal->prompt_mark_count++] = logical_row;
            }
            (void)terminal_append_command_record(terminal);
        } else if (payload_length != 0 && payload[0] == 'B') {
            TermCommandRecord *record = terminal_latest_command_record(terminal, true);
            record->input_row = terminal_logical_cursor_row(terminal);
            record->valid_mask |= TERM_COMMAND_INPUT_VALID;
        } else if (payload_length != 0 && payload[0] == 'C') {
            TermCommandRecord *record = terminal_latest_command_record(terminal, true);
            record->output_row = terminal_logical_cursor_row(terminal);
            record->valid_mask |= TERM_COMMAND_OUTPUT_VALID;
        } else if (payload_length != 0 && payload[0] == 'D') {
            TermCommandRecord *record = terminal_latest_command_record(terminal, true);
            record->finish_row = terminal_logical_cursor_row(terminal);
            record->exit_status = 0;
            if (payload_length > 2u && payload[1] == ';') {
                unsigned value = 0;
                bool valid = true;
                for (size_t index = 2; index < payload_length; index++) {
                    if (payload[index] < '0' || payload[index] > '9') {
                        valid = false;
                        break;
                    }
                    value = value * 10u + (unsigned)(payload[index] - '0');
                    if (value > 255u) {
                        valid = false;
                        break;
                    }
                }
                if (valid) record->exit_status = (int32_t)value;
            }
            record->valid_mask |= TERM_COMMAND_FINISH_VALID;
        }
    } else if (command == 7) {
        terminal_store_osc7_directory(terminal, bytes + separator + 1, length - separator - 1);
    } else if (command == 9) {
        const uint8_t *payload = bytes + separator + 1;
        size_t payload_length = length - separator - 1;
        if (payload_length >= 2u && payload[0] == '4' && payload[1] == ';') {
            size_t position = 2;
            unsigned state = 0;
            if (position < payload_length && payload[position] >= '0' && payload[position] <= '4') {
                state = (unsigned)(payload[position] - '0');
                position++;
            } else {
                return;
            }
            unsigned value = 0;
            if (position < payload_length && payload[position] == ';') {
                position++;
                bool digits = false;
                while (position < payload_length && payload[position] >= '0' && payload[position] <= '9') {
                    digits = true;
                    value = value * 10u + (unsigned)(payload[position] - '0');
                    if (value > 100u) value = 100u;
                    position++;
                }
                if (!digits) value = 0;
            }
            if (state != terminal->progress_state ||
                (state != 0 && value != terminal->progress_value)) {
                terminal->progress_state = (uint8_t)state;
                terminal->progress_value = (uint8_t)value;
                terminal->events |= TERM_EVENT_PROGRESS;
            }
        } else {
            sanitize_osc_text(payload, payload_length, terminal->notification_text);
            terminal->events |= TERM_EVENT_NOTIFICATION;
        }
    } else if (command == 777) {
        const uint8_t *payload = bytes + separator + 1;
        size_t payload_length = length - separator - 1;
        const char prefix[] = "notify;";
        if (payload_length > sizeof(prefix) - 1u && memcmp(payload, prefix, sizeof(prefix) - 1u) == 0) {
            sanitize_osc_text(payload + sizeof(prefix) - 1u,
                              payload_length - (sizeof(prefix) - 1u), terminal->notification_text);
            terminal->events |= TERM_EVENT_NOTIFICATION;
        }
    } else if (command == 52) {
        terminal_store_osc52(terminal, bytes + separator + 1, length - separator - 1);
    } else if (command == 8) {
        const uint8_t *payload = bytes + separator + 1;
        size_t payload_length = length - separator - 1;
        size_t uri_separator = 0;
        while (uri_separator < payload_length && payload[uri_separator] != ';') {
            uri_separator++;
        }
        if (uri_separator < payload_length) {
            terminal_set_pen_hyperlink(terminal,
                                       payload + uri_separator + 1,
                                       payload_length - uri_separator - 1);
        }
    }
}

static TermImagePlacement *terminal_place_image(TermTerminal *terminal, uint32_t image_id,
                                                uint16_t rows_span, uint16_t cols_span)
{
    TermImagePlacement *slot = NULL;
    for (size_t index = 0; index < TERM_IMAGE_MAX_PLACEMENTS; index++) {
        if (!terminal->image_placements[index].used) {
            slot = &terminal->image_placements[index];
            break;
        }
    }
    if (slot == NULL) {
        slot = &terminal->image_placements[0];
    }
    memset(slot, 0, sizeof(*slot));
    slot->used = true;
    slot->logical_row = term_scrollback_count(terminal) + terminal->cursor.row;
    slot->column = terminal->cursor.column;
    slot->image_id = image_id;
    slot->rows_span = rows_span;
    slot->cols_span = cols_span;
    slot->span_pending = rows_span == 0 || cols_span == 0;
    return slot;
}

void terminal_execute_apc(TermTerminal *terminal, const uint8_t *bytes, size_t length, bool truncated)
{
    if (terminal == NULL || bytes == NULL || length < 2u || bytes[0] != (uint8_t)'G') {
        return;
    }
    if (truncated) {
        terminal_discard_image_chunks(terminal);
        return;
    }
    size_t separator = length;
    bool have_separator = false;
    for (size_t index = 1; index < length; index++) {
        if (bytes[index] == (uint8_t)';') {
            separator = index;
            have_separator = true;
            break;
        }
    }
    char action = 0;
    char medium = 0;
    unsigned image_id = 0;
    unsigned columns_span = 0;
    unsigned rows_span = 0;
    unsigned more_chunks = 0;
    char delete_target = 0;
    bool quiet = false;
    if (separator > 1) {
        size_t key_start = 1;
        while (key_start < separator) {
            size_t key_end = key_start;
            while (key_end < separator && bytes[key_end] != (uint8_t)',') key_end++;
            if (key_end - key_start >= 3u && bytes[key_start + 1] == (uint8_t)'=') {
                const uint8_t *value = bytes + key_start + 2;
                size_t value_length = key_end - key_start - 2u;
                unsigned numeric = 0;
                bool numeric_valid = value_length != 0 && value_length <= 9u;
                for (size_t digit = 0; numeric_valid && digit < value_length; digit++) {
                    if (value[digit] < (uint8_t)'0' || value[digit] > (uint8_t)'9') numeric_valid = false;
                    else numeric = numeric * 10u + (unsigned)(value[digit] - (uint8_t)'0');
                }
                switch ((char)bytes[key_start]) {
                case 'a': if (value_length == 1) action = (char)value[0]; break;
                case 't': if (value_length == 1) medium = (char)value[0]; break;
                case 'i': if (numeric_valid) image_id = numeric; break;
                case 'c': if (numeric_valid && numeric <= 512u) columns_span = numeric; break;
                case 'r': if (numeric_valid && numeric <= 512u) rows_span = numeric; break;
                case 'm': if (numeric_valid) more_chunks = numeric; break;
                case 'd': if (value_length == 1) delete_target = (char)value[0]; break;
                case 'q': quiet = numeric_valid && numeric != 0; break;
                default: break;
                }
            }
            key_start = key_end + 1u;
        }
    }
    (void)quiet;
    if (action == 'q') {
        /* query: report support so applications can detect kitty graphics */
        char response[96];
        unsigned id = image_id != 0 ? image_id : 0u;
        int length_out = snprintf(response, sizeof(response),
                                  "\x1b_Gi=%u;OK\x1b\\", id);
        if (length_out > 0 && (size_t)length_out < sizeof(response)) {
            terminal_queue_output(terminal, response);
        }
        return;
    }
    if (action == 'd') {
        if (delete_target == 'a') {
            terminal_discard_image_chunks(terminal);
            term_image_payload_release(terminal);
            for (size_t index = 0; index < TERM_IMAGE_MAX_PLACEMENTS; index++) {
                memset(&terminal->image_placements[index], 0, sizeof(terminal->image_placements[index]));
            }
            terminal->events |= TERM_EVENT_IMAGE;
            return;
        }
        if (delete_target == 'i' && image_id != 0) {
            if (terminal->image_chunk_id == image_id) terminal_discard_image_chunks(terminal);
            if (terminal->image_event_id == image_id) term_image_payload_release(terminal);
            for (size_t index = 0; index < TERM_IMAGE_MAX_PLACEMENTS; index++) {
                if (terminal->image_placements[index].used &&
                    terminal->image_placements[index].image_id == image_id) {
                    memset(&terminal->image_placements[index], 0, sizeof(terminal->image_placements[index]));
                }
            }
            terminal->events |= TERM_EVENT_IMAGE;
            return;
        }
        return;
    }

    size_t chunk_offset = have_separator ? separator + 1u : separator;
    if (chunk_offset > length) chunk_offset = length;
    size_t chunk_length = length - chunk_offset;

    /* Grow on demand, including a byte for the final NUL. Transfer the
       completed allocation to the event instead of duplicating up to 4 MiB. */
    const size_t limit = TERM_STRING_CAPACITY * 512u;
    /* Only the first command describes a chunked transfer. An explicit
       new transmission supersedes any abandoned partial payload. */
    if (action == 'T' || action == 't') {
        if (terminal->image_chunk_buffer != NULL) terminal_discard_image_chunks(terminal);
        if (medium != 'f' && medium != 'd' && medium != 0) return;
        terminal->image_chunk_id = image_id != 0 ? image_id : 1u;
        terminal->image_chunk_medium = medium;
        terminal->image_chunk_rows = (uint16_t)rows_span;
        terminal->image_chunk_cols = (uint16_t)columns_span;
    } else if (action != 0 || terminal->image_chunk_buffer == NULL) {
        return;
    }
    if (chunk_length > limit - terminal->image_chunk_length) goto drop_chunk;
    size_t needed = terminal->image_chunk_length + chunk_length;
    if (needed == 0 && more_chunks == 0) goto drop_chunk;
    if (terminal->image_chunk_buffer == NULL || needed > terminal->image_chunk_capacity) {
        size_t capacity = needed;
        if (more_chunks != 0) {
            capacity = terminal->image_chunk_capacity == 0 ? 4096u : terminal->image_chunk_capacity;
            while (capacity < needed) capacity *= 2u;
        }
        uint8_t *grown = realloc(terminal->image_chunk_buffer, capacity + 1u);
        if (grown == NULL) goto drop_chunk;
        terminal->image_chunk_buffer = grown;
        terminal->image_chunk_capacity = capacity;
    }
    memcpy(terminal->image_chunk_buffer + terminal->image_chunk_length, bytes + chunk_offset, chunk_length);
    terminal->image_chunk_length = needed;
    if (more_chunks != 0) return;
    term_image_payload_release(terminal);
    terminal->image_event_buffer = terminal->image_chunk_buffer;
    terminal->image_event_buffer[needed] = '\0';
    terminal->image_event_length = needed;
    terminal->image_event_id = terminal->image_chunk_id;
    terminal->image_event_direct = terminal->image_chunk_medium != 'f';
    terminal->image_event_sixel = false;
    (void)terminal_place_image(terminal, terminal->image_event_id, terminal->image_chunk_rows,
                               terminal->image_chunk_cols);
    terminal->image_chunk_buffer = NULL;
    terminal_discard_image_chunks(terminal);
    terminal->events |= TERM_EVENT_IMAGE;
    return;

drop_chunk:
    terminal_discard_image_chunks(terminal);
}

bool term_image_is_placed(const TermTerminal *terminal, uint32_t image_id)
{
    if (terminal == NULL) return false;
    for (size_t i = 0; i < TERM_IMAGE_MAX_PLACEMENTS; i++) {
        const TermImagePlacement *p = &terminal->image_placements[i];
        if (p->used && p->image_id == image_id) return true;
    }
    return false;
}

size_t term_image_placement_count(const TermTerminal *terminal)
{
    if (terminal == NULL) return 0;
    size_t count = 0;
    for (size_t index = 0; index < TERM_IMAGE_MAX_PLACEMENTS; index++) {
        if (terminal->image_placements[index].used) count++;
    }
    return count;
}

bool term_image_placement_at(const TermTerminal *terminal, size_t index, TermImagePlacementInfo *out)
{
    if (terminal == NULL || out == NULL) return false;
    size_t seen = 0;
    for (size_t slot = 0; slot < TERM_IMAGE_MAX_PLACEMENTS; slot++) {
        const TermImagePlacement *placement = &terminal->image_placements[slot];
        if (!placement->used) continue;
        if (seen == index) {
            out->logical_row = placement->logical_row;
            out->column = placement->column;
            out->rows_span = placement->rows_span;
            out->cols_span = placement->cols_span;
            out->image_id = placement->image_id;
            out->span_pending = placement->span_pending;
            return true;
        }
        seen++;
    }
    return false;
}

bool term_image_set_span(TermTerminal *terminal, uint32_t image_id, uint16_t rows_span, uint16_t cols_span)
{
    if (terminal == NULL || rows_span == 0 || cols_span == 0) return false;
    for (size_t index = 0; index < TERM_IMAGE_MAX_PLACEMENTS; index++) {
        TermImagePlacement *placement = &terminal->image_placements[index];
        if (placement->used && placement->image_id == image_id) {
            placement->rows_span = rows_span;
            placement->cols_span = cols_span;
            placement->span_pending = false;
            return true;
        }
    }
    return false;
}

unsigned term_progress_state(const TermTerminal *terminal)
{
    return terminal->progress_state;
}

unsigned term_progress_value(const TermTerminal *terminal)
{
    return terminal->progress_value;
}

uint32_t term_image_event_id(const TermTerminal *terminal)
{
    return terminal == NULL ? 0 : terminal->image_event_id;
}

bool term_image_event_direct(const TermTerminal *terminal)
{
    return terminal != NULL && terminal->image_event_direct;
}

size_t term_image_copy_payload(const TermTerminal *terminal, char *destination, size_t capacity)
{
    if (terminal == NULL || destination == NULL || capacity == 0) return 0;
    size_t length = terminal->image_event_length;
    if (length >= capacity) length = capacity - 1u;
    if (terminal->image_event_buffer != NULL && length != 0) {
        memcpy(destination, terminal->image_event_buffer, length);
    }
    destination[length] = '\0';
    return length;
}

size_t term_image_payload_length(const TermTerminal *terminal)
{
    return terminal == NULL ? 0 : terminal->image_event_length;
}

void term_image_payload_release(TermTerminal *terminal)
{
    if (terminal == NULL) return;
    free(terminal->sixel_rgba);
    terminal->sixel_rgba = NULL;
    free(terminal->image_event_buffer);
    terminal->image_event_buffer = NULL;
    terminal->image_event_length = 0;
}

void terminal_finish_sixel(TermTerminal *terminal)
{
    if (terminal == NULL || !terminal->sixel_active) return;
    terminal->sixel_active = false;
    int width = 0;
    int height = 0;
    uint8_t *rgba = sixel_decoder_finish(&terminal->sixel_decoder, &width, &height);
    if (rgba == NULL) return;
    term_image_payload_release(terminal);
    terminal->sixel_rgba = rgba;
    terminal->sixel_width = width;
    terminal->sixel_height = height;

    TermImagePlacement *slot = NULL;
    for (size_t index = 0; index < TERM_IMAGE_MAX_PLACEMENTS; index++) {
        if (!terminal->image_placements[index].used) {
            slot = &terminal->image_placements[index];
            break;
        }
    }
    if (slot == NULL) {
        slot = &terminal->image_placements[0];
    }
    memset(slot, 0, sizeof(*slot));
    slot->used = true;
    slot->logical_row = term_scrollback_count(terminal) + terminal->cursor.row;
    slot->column = terminal->cursor.column;
    terminal->sixel_id_counter++;
    slot->image_id = 0xff000000u + (terminal->sixel_id_counter & 0x00ffffffu);
    slot->span_pending = true;
    terminal->image_event_sixel = true;
    terminal->image_event_id = slot->image_id;
    terminal->events |= TERM_EVENT_IMAGE;
}

bool term_image_event_sixel(const TermTerminal *terminal)
{
    return terminal != NULL && terminal->image_event_sixel;
}

uint8_t *term_sixel_take_rgba(TermTerminal *terminal, int *width, int *height)
{
    if (terminal == NULL) return NULL;
    if (width != NULL) *width = terminal->sixel_width;
    if (height != NULL) *height = terminal->sixel_height;
    uint8_t *rgba = terminal->sixel_rgba;
    terminal->sixel_rgba = NULL;
    return rgba;
}
