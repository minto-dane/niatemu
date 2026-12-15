#include "core/core_internal.h"

#include <string.h>


size_t terminal_index(const TermTerminal *terminal, uint16_t row, uint16_t column)
{
    return (size_t)terminal->screen_order[row] * terminal->max_columns + column;
}

const TermCell *term_row_cells(const TermTerminal *terminal, uint16_t row, uint16_t *columns_out)
{
    if (terminal == NULL || row >= terminal->rows || terminal->screen == NULL) {
        return NULL;
    }
    if (columns_out != NULL) {
        *columns_out = terminal->columns;
    }
    return &terminal->screen[terminal_index(terminal, row, 0)];
}

TermCell terminal_blank_like(const TermTerminal *terminal)
{
    TermCell cell = terminal->pen;
    cell.scalar = ' ';
    cell.width = 1;
    cell.continuation = false;
    /* erased cells must not retain the hyperlink: besides matching kitty/xterm
       behavior (erased regions are not clickable), a blank that carried the
       pen's hyperlink would be a shared-reference cell, and every bulk blank
       fill would need ref counting — stripping it here removes that whole
       class of accounting bugs */
    cell.hyperlink = 0;
    return cell;
}


void terminal_assign_cell(TermTerminal *terminal, uint16_t row, uint16_t column, TermCell cell)
{
    size_t index = terminal_index(terminal, row, column);
    TermCell old_cell = terminal->screen[index];
    bool new_shared = terminal_composed_scalar(cell.scalar) || cell.hyperlink != 0;
    bool old_shared = terminal_composed_scalar(old_cell.scalar) || old_cell.hyperlink != 0;
    if (!new_shared && !old_shared) {
        terminal->screen[index] = cell;
        return;
    }
    terminal_cell_ref(terminal, cell);
    terminal->screen[index] = cell;
    terminal_cell_unref(terminal, old_cell);
}

void terminal_clear_cell(TermTerminal *terminal, uint16_t row, uint16_t column)
{
    if (row >= terminal->rows || column >= terminal->columns) {
        return;
    }

    TermCell cell = terminal->screen[terminal_index(terminal, row, column)];
    TermCell blank = terminal_blank_like(terminal);
    if (cell.continuation && column > 0) {
        terminal_assign_cell(terminal, row, (uint16_t)(column - 1), blank);
    } else if (cell.width == 2 && column + 1 < terminal->columns) {
        terminal_assign_cell(terminal, row, (uint16_t)(column + 1), blank);
    }
    terminal_assign_cell(terminal, row, column, blank);
}

void terminal_clear_range(TermTerminal *terminal, uint16_t row, uint16_t first, uint16_t last)
{
    if (row >= terminal->rows || first >= terminal->columns) {
        return;
    }
    if (last >= terminal->columns) {
        last = (uint16_t)(terminal->columns - 1);
    }
    if (first > last) {
        return;
    }

    if (first > 0 && terminal->screen[terminal_index(terminal, row, first)].continuation) {
        first--;
    }
    if (last + 1 < terminal->columns && terminal->screen[terminal_index(terminal, row, last)].width == 2) {
        last++;
    }

    TermCell blank = terminal_blank_like(terminal);
    for (uint16_t column = first; column <= last; column++) {
        terminal_assign_cell(terminal, row, column, blank);
        if (column == UINT16_MAX) {
            break;
        }
    }
    if (last >= terminal->columns - 1) {
        terminal->screen_wrapped[terminal->screen_order[row]] = 0;
    }
}

static void clear_row_after_transfer(TermTerminal *terminal, uint16_t row, uint16_t transferred)
{
    TermCell *cells = &terminal->screen[terminal_index(terminal, row, 0)];
    uint16_t width = terminal->columns;
    if (terminal_has_shared_cells(terminal)) {
        for (uint16_t col = transferred; col < width; col++) {
            terminal_cell_unref(terminal, cells[col]);
        }
    }
    /* Repeated scrolling usually erases with exactly the same pen. A
       reference-free tile lets libc fill a typical row in one copy. */
    TermCell blank = terminal_blank_like(terminal);
    const TermCell *key = terminal->blank_run;
    size_t tile = sizeof(terminal->blank_run) / sizeof(*key);
    if (key->width == 0 || key->attrs != blank.attrs || key->drawn != blank.drawn ||
        key->foreground != blank.foreground || key->background != blank.background) {
        for (size_t i = 0; i < tile; i++) terminal->blank_run[i] = blank;
    }
    for (size_t i = 0; i < width; i += tile) {
        size_t n = width - i < tile ? width - i : tile;
        memcpy(cells + i, terminal->blank_run, n * sizeof(*cells));
    }
    terminal->screen_wrapped[terminal->screen_order[row]] = 0;
}

void terminal_clear_row(TermTerminal *terminal, uint16_t row)
{
    if (row < terminal->rows) clear_row_after_transfer(terminal, row, 0);
}

void terminal_reset_row_lengths(TermTerminal *terminal)
{
    for (uint16_t row = 0; row < terminal->max_rows; row++) {
        terminal_clear_row(terminal, row);
    }
}

void grid_normalize_wide_row(TermTerminal *terminal, uint16_t row)
{
    if (row >= terminal->rows) {
        return;
    }
    for (uint16_t column = 0; column < terminal->columns; column++) {
        TermCell *cell = &terminal->screen[terminal_index(terminal, row, column)];
        bool broken = false;
        if (cell->continuation) {
            broken = column == 0;
            if (!broken) {
                const TermCell *left = &terminal->screen[terminal_index(terminal, row, (uint16_t)(column - 1))];
                broken = left->width != 2 || left->continuation;
            }
        } else if (cell->width == 2) {
            broken = column + 1 >= terminal->columns;
            if (!broken) {
                const TermCell *right = &terminal->screen[terminal_index(terminal, row, (uint16_t)(column + 1))];
                broken = !right->continuation;
            }
        }
        if (broken) {
            terminal_assign_cell(terminal, row, column, terminal_blank_like(terminal));
        }
    }
}

static uint16_t clamp_amount(uint16_t amount, uint16_t limit)
{
    return amount == 0 || amount > limit ? limit : amount;
}

/* Wrapped flags and cell references belong to physical rows. Rotate just
   their indices, even for partial-height scrolling regions (e.g. editors). */
static void rotate_rows(uint16_t *order, uint16_t height, uint16_t amount, bool down)
{
    if (amount == height) return;
    size_t keep = (size_t)height - amount;
    uint16_t *head = order + (down ? keep : 0);
    uint16_t *tail = order + (down ? 0 : keep);
    uint16_t *dst = order + (down ? amount : 0);
    uint16_t *src = order + (down ? 0 : amount);
    if (amount == 1) {
        uint16_t first = *head;
        memmove(dst, src, keep * sizeof(*order));
        *tail = first;
    } else {
        uint16_t saved[1024]; /* validated max_rows */
        memcpy(saved, head, amount * sizeof(*order));
        memmove(dst, src, keep * sizeof(*order));
        memcpy(tail, saved, amount * sizeof(*order));
    }
}

static bool adjust_logical_row(uint32_t *row)
{
    if (*row == 0) return false;
    (*row)--;
    return true;
}

static void grid_adjust_marks_for_eviction(TermTerminal *terminal)
{
    if (!terminal->scroll_metadata_pending) return;
    while (terminal->prompt_mark_count != 0 && terminal->prompt_marks[0] == 0) {
        memmove(terminal->prompt_marks, terminal->prompt_marks + 1,
                (size_t)(terminal->prompt_mark_count - 1u) * sizeof(terminal->prompt_marks[0]));
        terminal->prompt_mark_count--;
    }
    for (uint16_t index = 0; index < terminal->prompt_mark_count; index++) {
        if (!adjust_logical_row(&terminal->prompt_marks[index])) {
            memmove(&terminal->prompt_marks[index], &terminal->prompt_marks[index + 1u],
                    (size_t)(terminal->prompt_mark_count - index - 1u) * sizeof(terminal->prompt_marks[0]));
            terminal->prompt_mark_count--;
            if (index == 0) break;
            index--;
        }
    }
    bool pending = terminal->prompt_mark_count != 0;
    for (size_t index = 0; index < TERM_IMAGE_MAX_PLACEMENTS; index++) {
        TermImagePlacement *placement = &terminal->image_placements[index];
        if (placement->used && !adjust_logical_row(&placement->logical_row)) {
            memset(placement, 0, sizeof(*placement));
        }
        if (placement->used) pending = true;
    }
    for (uint8_t index = 0; index < terminal->command_record_count; index++) {
        unsigned position = (unsigned)((terminal->command_record_start + index) % 64u);
        TermCommandRecord *record = &terminal->command_records[position];
        if (!adjust_logical_row(&record->prompt_row)) record->valid_mask = 0;
        if ((record->valid_mask & TERM_COMMAND_INPUT_VALID) != 0 &&
            !adjust_logical_row(&record->input_row)) record->valid_mask &= (uint8_t)~TERM_COMMAND_INPUT_VALID;
        if ((record->valid_mask & TERM_COMMAND_OUTPUT_VALID) != 0 &&
            !adjust_logical_row(&record->output_row)) record->valid_mask &= (uint8_t)~TERM_COMMAND_OUTPUT_VALID;
        if ((record->valid_mask & TERM_COMMAND_FINISH_VALID) != 0 &&
            !adjust_logical_row(&record->finish_row)) record->valid_mask &= (uint8_t)~TERM_COMMAND_FINISH_VALID;
        if (record->prompt_row != 0 || record->valid_mask != 0) pending = true;
    }
    terminal->scroll_metadata_pending = pending;
}

static void move_row_to_scrollback(TermTerminal *terminal, uint16_t row)
{
    uint16_t slot;
    if (terminal->scrollback_count < terminal->scrollback_limit) {
        slot = (uint16_t)((terminal->scrollback_start + terminal->scrollback_count) % terminal->scrollback_limit);
        terminal->scrollback_count++;
    } else {
        slot = terminal->scrollback_start;
        terminal->scrollback_start = (uint16_t)((terminal->scrollback_start + 1) % terminal->scrollback_limit);
        grid_adjust_marks_for_eviction(terminal);
    }

    TermCell *source = &terminal->screen[terminal_index(terminal, row, 0)];
    uint8_t wrapped = terminal->screen_wrapped[terminal->screen_order[row]];
    uint16_t moved = scrollback_line_store(terminal, slot, source, terminal->columns, wrapped, true);
    clear_row_after_transfer(terminal, row, moved);
    terminal->scrollback_epoch++;
    terminal->events |= TERM_EVENT_SCROLLBACK_CHANGED;
}

void grid_clear_scrollback(TermTerminal *terminal)
{
    for (uint16_t line = 0; line < terminal->scrollback_count; line++) {
        uint16_t slot = (uint16_t)((terminal->scrollback_start + line) % terminal->scrollback_limit);
        scrollback_line_release(terminal, slot);
    }
    terminal->scrollback_start = 0;
    terminal->scrollback_count = 0;
    terminal->scrollback_epoch++;
    terminal->events |= TERM_EVENT_SCROLLBACK_CHANGED;
}

static bool horizontal_scroll_full_width(const TermTerminal *terminal)
{
    return (terminal->modes & TERM_MODE_LEFT_RIGHT_MARGINS) == 0 ||
           (terminal->left_margin == 0 && terminal->right_margin == terminal->columns - 1);
}

static void copy_screen_row_columns(TermTerminal *terminal, uint16_t destination, uint16_t source,
                                    uint16_t first, uint16_t last)
{
    if (destination == source) return;
    for (uint16_t column = first; column <= last; column++) {
        size_t index = terminal_index(terminal, source, column);
        terminal_assign_cell(terminal, destination, column, terminal->screen[index]);
    }
}

static void clear_screen_row_columns(TermTerminal *terminal, uint16_t row,
                                     uint16_t first, uint16_t last)
{
    terminal_clear_range(terminal, row, first, last);
}

void grid_scroll_up(TermTerminal *terminal, uint16_t amount)
{
    uint16_t top = terminal->scroll_top;
    uint16_t bottom = terminal->scroll_bottom;
    uint16_t height = (uint16_t)(bottom - top + 1);
    amount = clamp_amount(amount, height);
    bool full_screen = top == 0 && bottom == terminal->rows - 1;
    bool full_width = horizontal_scroll_full_width(terminal);

    if (full_width) {
        bool save = full_screen && terminal->active_screen == TERM_SCREEN_NORMAL &&
                    terminal->scrollback_limit != 0;
        for (uint16_t i = 0; i < amount; i++) {
            if (save) move_row_to_scrollback(terminal, i);
            else terminal_clear_row(terminal, (uint16_t)(top + i));
        }
        rotate_rows(terminal->screen_order + top, height, amount, false);
    } else {
        uint16_t left = terminal->left_margin;
        uint16_t right = terminal->right_margin;
        {
        for (int row = top; row + amount <= bottom; row++) {
            copy_screen_row_columns(terminal, (uint16_t)row, (uint16_t)(row + amount), left, right);
        }
        for (int row = bottom - amount + 1; row <= bottom; row++) {
            clear_screen_row_columns(terminal, (uint16_t)row, left, right);
        }
        }
    }
    if (!full_width) {
        for (uint16_t row = top; row <= bottom; row++) grid_normalize_wide_row(terminal, row);
    }
    terminal->events |= TERM_EVENT_SCREEN_CHANGED;
}

void grid_scroll_down(TermTerminal *terminal, uint16_t amount)
{
    uint16_t top = terminal->scroll_top;
    uint16_t bottom = terminal->scroll_bottom;
    uint16_t height = (uint16_t)(bottom - top + 1);
    amount = clamp_amount(amount, height);
    bool full_width = horizontal_scroll_full_width(terminal);

    if (full_width) {
        rotate_rows(terminal->screen_order + top, height, amount, true);
        for (int row = top; row < top + amount; row++) {
            terminal_clear_row(terminal, (uint16_t)row);
        }
    } else {
        uint16_t left = terminal->left_margin;
        uint16_t right = terminal->right_margin;
        for (int row = bottom; row - amount >= top; row--) {
            copy_screen_row_columns(terminal, (uint16_t)row, (uint16_t)(row - amount), left, right);
        }
        for (int row = top; row < top + amount; row++) {
            clear_screen_row_columns(terminal, (uint16_t)row, left, right);
        }
    }
    if (!full_width) {
        for (uint16_t row = top; row <= bottom; row++) grid_normalize_wide_row(terminal, row);
    }
    terminal->events |= TERM_EVENT_SCREEN_CHANGED;
}

void grid_insert_lines(TermTerminal *terminal, uint16_t amount)
{
    if (terminal->cursor.row < terminal->scroll_top || terminal->cursor.row > terminal->scroll_bottom) {
        return;
    }
    bool full_width = horizontal_scroll_full_width(terminal);
    if (!full_width &&
        (terminal->cursor.column < terminal->left_margin || terminal->cursor.column > terminal->right_margin)) {
        return;
    }
    uint16_t height = (uint16_t)(terminal->scroll_bottom - terminal->cursor.row + 1);
    amount = clamp_amount(amount, height);
    if (!full_width) terminal->cursor.column = terminal->left_margin;

    if (full_width) {
        rotate_rows(terminal->screen_order + terminal->cursor.row, height, amount, true);
    } else {
        for (int row = terminal->scroll_bottom; row - amount >= terminal->cursor.row; row--) {
            copy_screen_row_columns(terminal, (uint16_t)row, (uint16_t)(row - amount), terminal->left_margin, terminal->right_margin);
        }
    }
    for (int row = terminal->cursor.row; row < terminal->cursor.row + amount; row++) {
        if (full_width) terminal_clear_row(terminal, (uint16_t)row);
        else clear_screen_row_columns(terminal, (uint16_t)row, terminal->left_margin, terminal->right_margin);
    }
    if (!full_width) {
        for (uint16_t row = terminal->cursor.row; row <= terminal->scroll_bottom; row++) {
            grid_normalize_wide_row(terminal, row);
        }
    }
    terminal->events |= TERM_EVENT_SCREEN_CHANGED | TERM_EVENT_CURSOR_CHANGED;
}

void grid_delete_lines(TermTerminal *terminal, uint16_t amount)
{
    if (terminal->cursor.row < terminal->scroll_top || terminal->cursor.row > terminal->scroll_bottom) {
        return;
    }
    bool full_width = horizontal_scroll_full_width(terminal);
    if (!full_width &&
        (terminal->cursor.column < terminal->left_margin || terminal->cursor.column > terminal->right_margin)) {
        return;
    }
    uint16_t height = (uint16_t)(terminal->scroll_bottom - terminal->cursor.row + 1);
    amount = clamp_amount(amount, height);
    if (!full_width) terminal->cursor.column = terminal->left_margin;

    if (full_width) {
        rotate_rows(terminal->screen_order + terminal->cursor.row, height, amount, false);
    } else {
        for (int row = terminal->cursor.row; row + amount <= terminal->scroll_bottom; row++) {
            copy_screen_row_columns(terminal, (uint16_t)row, (uint16_t)(row + amount), terminal->left_margin, terminal->right_margin);
        }
    }
    for (int row = terminal->scroll_bottom - amount + 1; row <= terminal->scroll_bottom; row++) {
        if (full_width) terminal_clear_row(terminal, (uint16_t)row);
        else clear_screen_row_columns(terminal, (uint16_t)row, terminal->left_margin, terminal->right_margin);
    }
    if (!full_width) {
        for (uint16_t row = terminal->cursor.row; row <= terminal->scroll_bottom; row++) {
            grid_normalize_wide_row(terminal, row);
        }
    }
    terminal->events |= TERM_EVENT_SCREEN_CHANGED | TERM_EVENT_CURSOR_CHANGED;
}

void grid_insert_cells(TermTerminal *terminal, uint16_t amount)
{
    uint16_t row = terminal->cursor.row;
    uint16_t column = terminal->cursor.column;
    uint16_t left = (terminal->modes & TERM_MODE_LEFT_RIGHT_MARGINS) != 0 ? terminal->left_margin : 0;
    uint16_t end = (terminal->modes & TERM_MODE_LEFT_RIGHT_MARGINS) != 0
        ? (uint16_t)(terminal->right_margin + 1u) : terminal->columns;
    if (column < left || column >= end) return;
    uint16_t width = (uint16_t)(end - column);
    amount = clamp_amount(amount, width);

    TermCell original[2048]; /* max_columns is invariant-capped at 2048 (config validation) */
    memcpy(original, &terminal->screen[terminal_index(terminal, row, 0)],
           (size_t)terminal->max_columns * sizeof(TermCell));
    for (uint16_t i = 0; i < terminal->max_columns; i++) {
        terminal_cell_ref(terminal, original[i]);
    }
    for (uint16_t target = column; target < end; target++) {
        TermCell cell = terminal_blank_like(terminal);
        if (target >= column + amount) {
            cell = original[target - amount];
        }
        terminal_assign_cell(terminal, row, target, cell);
    }
    for (uint16_t i = 0; i < terminal->max_columns; i++) {
        terminal_cell_unref(terminal, original[i]);
    }
    grid_normalize_wide_row(terminal, row);
    terminal->events |= TERM_EVENT_SCREEN_CHANGED;
}

void grid_delete_cells(TermTerminal *terminal, uint16_t amount)
{
    uint16_t row = terminal->cursor.row;
    uint16_t column = terminal->cursor.column;
    uint16_t left = (terminal->modes & TERM_MODE_LEFT_RIGHT_MARGINS) != 0 ? terminal->left_margin : 0;
    uint16_t end = (terminal->modes & TERM_MODE_LEFT_RIGHT_MARGINS) != 0
        ? (uint16_t)(terminal->right_margin + 1u) : terminal->columns;
    if (column < left || column >= end) return;
    uint16_t width = (uint16_t)(end - column);
    amount = clamp_amount(amount, width);

    TermCell original[2048]; /* max_columns is invariant-capped at 2048 (config validation) */
    memcpy(original, &terminal->screen[terminal_index(terminal, row, 0)],
           (size_t)terminal->max_columns * sizeof(TermCell));
    for (uint16_t i = 0; i < terminal->max_columns; i++) {
        terminal_cell_ref(terminal, original[i]);
    }
    for (uint16_t target = column; target < end; target++) {
        TermCell cell = terminal_blank_like(terminal);
        if ((uint32_t)target + amount < end) {
            cell = original[target + amount];
        }
        terminal_assign_cell(terminal, row, target, cell);
    }
    for (uint16_t i = 0; i < terminal->max_columns; i++) {
        terminal_cell_unref(terminal, original[i]);
    }
    grid_normalize_wide_row(terminal, row);
    terminal->events |= TERM_EVENT_SCREEN_CHANGED;
}

void grid_erase_cells(TermTerminal *terminal, uint16_t amount)
{
    uint16_t column = terminal->cursor.column;
    uint16_t width = (uint16_t)(terminal->columns - column);
    amount = clamp_amount(amount, width);
    terminal_clear_range(terminal, terminal->cursor.row, column, (uint16_t)(column + amount - 1));
    terminal->events |= TERM_EVENT_SCREEN_CHANGED;
}

void grid_shift_columns_at(TermTerminal *terminal, uint16_t amount, bool left, uint16_t first_column)
{
    if (terminal->cursor.row < terminal->scroll_top || terminal->cursor.row > terminal->scroll_bottom ||
        terminal->cursor.column < terminal->left_margin || terminal->cursor.column > terminal->right_margin) {
        return;
    }
    uint16_t first = first_column < terminal->left_margin ? terminal->left_margin : first_column;
    uint16_t last = terminal->right_margin;
    uint16_t width = (uint16_t)(last - first + 1u);
    amount = clamp_amount(amount, width);

    for (uint16_t row = terminal->scroll_top; row <= terminal->scroll_bottom; row++) {
        TermCell original[2048]; /* max_columns is invariant-capped at 2048 (config validation) */
        memcpy(original, &terminal->screen[terminal_index(terminal, row, 0)],
               (size_t)terminal->max_columns * sizeof(TermCell));
        for (uint16_t i = 0; i < terminal->max_columns; i++) {
            terminal_cell_ref(terminal, original[i]);
        }
        for (uint16_t target = first; target <= last; target++) {
            TermCell cell = terminal_blank_like(terminal);
            uint32_t source = left ? (uint32_t)target + amount : (uint32_t)target - amount;
            if ((left && source <= last) || (!left && target >= first + amount && source >= first)) {
                cell = original[source];
            }
            terminal_assign_cell(terminal, row, target, cell);
            if (target == UINT16_MAX) break;
        }
        for (uint16_t i = 0; i < terminal->max_columns; i++) {
            terminal_cell_unref(terminal, original[i]);
        }
        grid_normalize_wide_row(terminal, row);
        if (row == UINT16_MAX) break;
    }
    terminal->events |= TERM_EVENT_SCREEN_CHANGED;
}

void grid_shift_columns(TermTerminal *terminal, uint16_t amount, bool left)
{
    grid_shift_columns_at(terminal, amount, left, terminal->left_margin);
}

void terminal_back_index(TermTerminal *terminal)
{
    if (terminal->cursor.column == terminal->left_margin) {
        grid_shift_columns_at(terminal, 1, false, terminal->cursor.column);
    } else {
        (void)terminal_cursor_back_one(terminal);
    }
    terminal->wrap_pending = false;
    terminal->events |= TERM_EVENT_CURSOR_CHANGED;
}

void terminal_forward_index(TermTerminal *terminal)
{
    if (terminal->cursor.column == terminal->right_margin) {
        grid_shift_columns_at(terminal, 1, true, terminal->left_margin);
    } else {
        uint16_t edge = (terminal->modes & TERM_MODE_LEFT_RIGHT_MARGINS) != 0 &&
            terminal->cursor.column <= terminal->right_margin ? terminal->right_margin : (uint16_t)(terminal->columns - 1);
        if (terminal->cursor.column < edge) terminal->cursor.column++;
    }
    terminal->wrap_pending = false;
    terminal->events |= TERM_EVENT_CURSOR_CHANGED;
}

static uint32_t map_dec_special_graphics(uint32_t scalar)
{
    static const uint32_t map[32] = {
        0x00a0, 0x25c6, 0x2592, 0x2409, 0x240c, 0x240d, 0x240a, 0x00b0,
        0x00b1, 0x2424, 0x240b, 0x2518, 0x2510, 0x250c, 0x2514, 0x253c,
        0x23ba, 0x23bb, 0x2500, 0x23bc, 0x23bd, 0x251c, 0x2524, 0x2534,
        0x252c, 0x2502, 0x2264, 0x2265, 0x03c0, 0x2260, 0x00a3, 0x00b7,
    };
    if (scalar < 0x5f || scalar > 0x7e) {
        return scalar;
    }
    return map[scalar - 0x5f];
}

static bool terminal_append_grapheme_scalar(TermTerminal *terminal, uint32_t scalar)
{
    if (!terminal->parser.last_glyph_valid ||
        terminal->parser.last_glyph_row >= terminal->rows ||
        terminal->parser.last_glyph_column >= terminal->columns) {
        return false;
    }
    uint16_t row = terminal->parser.last_glyph_row;
    uint16_t column = terminal->parser.last_glyph_column;
    const TermCell *base = term_cell_at(terminal, row, column);
    if (base == NULL || base->continuation || base->width == 0) {
        return false;
    }

    uint32_t scalars[TERM_COMPOSED_MAX_SCALARS];
    size_t length = term_cell_grapheme(terminal, base, scalars, TERM_COMPOSED_MAX_SCALARS);
    if (length == 0 || length >= TERM_COMPOSED_MAX_SCALARS) {
        return false;
    }
    scalars[length++] = scalar;
    uint32_t composed = terminal_compose_scalars(terminal, scalars, length);
    if (composed == UINT32_MAX) {
        return false;
    }

    TermCell replacement = *base;
    replacement.scalar = composed;
    terminal_assign_cell(terminal, row, column, replacement);
    terminal->events |= TERM_EVENT_SCREEN_CHANGED;
    return true;
}

void terminal_line_feed(TermTerminal *terminal)
{
    terminal->wrap_pending = false;
    if ((terminal->modes & TERM_MODE_AUTOMATIC_NEWLINE) != 0) terminal->cursor.column = 0;
    if (terminal->cursor.row == terminal->scroll_bottom) {
        grid_scroll_up(terminal, 1);
    } else if (terminal->cursor.row + 1 < terminal->rows) {
        terminal->cursor.row++;
    }
    terminal->events |= TERM_EVENT_CURSOR_CHANGED;
}

void terminal_reverse_index(TermTerminal *terminal)
{
    terminal->wrap_pending = false;
    if (terminal->cursor.row == terminal->scroll_top) {
        grid_scroll_down(terminal, 1);
    } else if (terminal->cursor.row > 0) {
        terminal->cursor.row--;
    }
    terminal->events |= TERM_EVENT_CURSOR_CHANGED;
}

static uint16_t terminal_right_edge(const TermTerminal *terminal)
{
    if ((terminal->modes & TERM_MODE_LEFT_RIGHT_MARGINS) == 0 ||
        terminal->cursor.column > terminal->right_margin) {
        return (uint16_t)(terminal->columns - 1);
    }
    return terminal->right_margin;
}

static void terminal_wrap_return(TermTerminal *terminal)
{
    terminal->screen_wrapped[terminal->screen_order[terminal->cursor.row]] = 1;
    terminal->cursor.column = (terminal->modes & TERM_MODE_LEFT_RIGHT_MARGINS) != 0
        ? terminal->left_margin : 0;
    terminal->wrap_pending = false;
    terminal->events |= TERM_EVENT_CURSOR_CHANGED;
}

void terminal_carriage_return(TermTerminal *terminal)
{
    uint16_t before_column = terminal->cursor.column;
    uint16_t before_row = terminal->cursor.row;
    terminal->cursor.column = 0;
    if ((terminal->modes & TERM_MODE_LEFT_RIGHT_MARGINS) != 0) {
        if ((terminal->modes & TERM_MODE_ORIGIN) != 0) {
            terminal->cursor.column = terminal->left_margin;
        } else if ((terminal->margin_options & 1u) != 0 && before_column >= terminal->left_margin &&
                   ((terminal->margin_options & 4u) != 0 ||
                    (before_row >= terminal->scroll_top && before_row <= terminal->scroll_bottom))) {
            terminal->cursor.column = (terminal->margin_options & 2u) != 0 && before_column > terminal->right_margin
                ? 0 : terminal->left_margin;
        }
    }
    terminal->wrap_pending = false;
    terminal->events |= TERM_EVENT_CURSOR_CHANGED;
}

static bool terminal_reverse_wrap_once(TermTerminal *terminal)
{
    if ((terminal->modes & TERM_MODE_AUTOWRAP) == 0 ||
        (terminal->modes & (TERM_MODE_REVERSE_WRAP | TERM_MODE_REVERSE_WRAP_EXTENDED)) == 0) {
        return false;
    }
    uint16_t left = (terminal->modes & TERM_MODE_LEFT_RIGHT_MARGINS) != 0 ? terminal->left_margin : 0;
    if (terminal->cursor.column != left || terminal->cursor.row < terminal->scroll_top) {
        return false;
    }
    if (terminal->cursor.row == terminal->scroll_top &&
        (terminal->modes & TERM_MODE_REVERSE_WRAP_EXTENDED) == 0) {
        return false;
    }
    if ((terminal->modes & TERM_MODE_REVERSE_WRAP_EXTENDED) != 0) {
        terminal->cursor.row = terminal->cursor.row == terminal->scroll_top
            ? terminal->scroll_bottom : (uint16_t)(terminal->cursor.row - 1u);
    } else {
        uint16_t previous = (uint16_t)(terminal->cursor.row - 1u);
        if (terminal->screen_wrapped[terminal->screen_order[previous]] == 0) {
            return false;
        }
        terminal->cursor.row = previous;
    }
    terminal->cursor.column = (terminal->modes & TERM_MODE_LEFT_RIGHT_MARGINS) != 0
        ? terminal->right_margin : (uint16_t)(terminal->columns - 1);
    return true;
}

void terminal_backspace(TermTerminal *terminal)
{
    uint16_t left = (terminal->modes & TERM_MODE_LEFT_RIGHT_MARGINS) != 0 &&
        terminal->cursor.column >= terminal->left_margin ? terminal->left_margin : 0;
    if (terminal->cursor.column > left) {
        terminal->cursor.column--;
    } else {
        (void)terminal_reverse_wrap_once(terminal);
    }
    terminal->wrap_pending = false;
    terminal->events |= TERM_EVENT_CURSOR_CHANGED;
}

bool terminal_cursor_back_one(TermTerminal *terminal)
{
    uint16_t left = (terminal->modes & TERM_MODE_LEFT_RIGHT_MARGINS) != 0 &&
        terminal->cursor.column >= terminal->left_margin ? terminal->left_margin : 0;
    if (terminal->cursor.column > left) {
        terminal->cursor.column--;
        return true;
    }
    return terminal_reverse_wrap_once(terminal);
}

void terminal_tab(TermTerminal *terminal)
{
    uint16_t edge = (terminal->modes & TERM_MODE_LEFT_RIGHT_MARGINS) != 0
        ? terminal->right_margin : (uint16_t)(terminal->columns - 1);
    uint16_t next = edge;
    for (uint16_t column = (uint16_t)(terminal->cursor.column + 1); column <= edge; column++) {
        if (terminal_tab_stop_get(terminal, column)) {
            next = column;
            break;
        }
    }
    terminal->cursor.column = next;
    terminal->wrap_pending = false;
    terminal->events |= TERM_EVENT_CURSOR_CHANGED;
}

/* Commit a run inside one row. Only the final glyph is observable by
   REP, a combining mark, cursor queries or the next write. Stop BEFORE
   anything that needs charset, grapheme, wide-pair or refcount handling. */
size_t terminal_put_ascii(TermTerminal *terminal, const uint8_t *bytes, size_t length)
{
    if (terminal->single_shift != 0 || terminal->gsets[terminal->gl_charset & 3u] == '0' ||
        (terminal->parser.grapheme_have_last && terminal->parser.grapheme_last >= 0x80u) ||
        (terminal->modes & TERM_MODE_INSERT) != 0 || terminal->pen.hyperlink != 0 ||
        (terminal->wrap_pending && (terminal->modes & TERM_MODE_AUTOWRAP) != 0)) return 0;

    uint16_t row = terminal->cursor.row;
    uint16_t start = terminal->cursor.column;
    uint16_t edge = terminal_right_edge(terminal);
    if (row >= terminal->rows || start > edge || edge >= terminal->columns) return 0;
    size_t span = (size_t)edge + 1u - start;
    if (span > length) span = length;
    TermCell *dst = &terminal->screen[terminal_index(terminal, row, start)];
    TermCell cell = terminal->pen;
    cell.width = 1;
    cell.continuation = false;
    cell.drawn = true;
    size_t n = 0;
    for (; n < span; n++) {
        uint8_t c = bytes[n];
        if (c < 0x20 || c > 0x7e || dst[n].width != 1 || dst[n].continuation ||
            dst[n].hyperlink != 0 || terminal_composed_scalar(dst[n].scalar)) break;
        cell.scalar = c;
        dst[n] = cell;
    }
    if (n == 0) return 0;
    uint16_t last = (uint16_t)(start + n - 1u);
    terminal->parser.grapheme_last = cell.scalar;
    terminal->parser.grapheme_have_last = true;
    terminal->parser.repeat_scalars[0] = cell.scalar;
    terminal->parser.repeat_length = 1;
    terminal->parser.last_glyph_row = row;
    terminal->parser.last_glyph_column = last;
    terminal->parser.last_glyph_valid = true;
    terminal->wrap_pending = last == edge;
    terminal->cursor.column = last == edge ? edge : (uint16_t)(last + 1u);
    terminal->events |= TERM_EVENT_SCREEN_CHANGED | TERM_EVENT_CURSOR_CHANGED;
    return n;
}

/* Batch whole UTF-8 scalars within one row. Speculatively advance the
   segmentation state only for a committed glyph. Non-breaks, partial or
   malformed input and intersecting wide pairs go to the byte dispatcher. */
size_t terminal_put_utf8(TermTerminal *t, const uint8_t *bytes, size_t length)
{
    if (t->single_shift != 0 || t->gsets[t->gl_charset & 3u] == '0' ||
        (t->modes & TERM_MODE_INSERT) != 0 || t->pen.hyperlink != 0 || t->wrap_pending) return 0;
    uint16_t edge = terminal_right_edge(t);
    uint16_t col = t->cursor.column;
    if (t->cursor.row >= t->rows || col > edge || edge >= t->columns) return 0;
    TermCell *row = &t->screen[terminal_index(t, t->cursor.row, 0)];
    TermCell head = t->pen, tail = terminal_blank_like(t);
    head.continuation = false;
    tail.width = 0;
    tail.continuation = true;
    head.drawn = tail.drawn = true;
    utf8proc_int32_t previous = (utf8proc_int32_t)t->parser.grapheme_last;
    utf8proc_int32_t state = t->parser.grapheme_state;
    size_t n = 0;
    while (col <= edge && n < length && bytes[n] >= 0xc2u) {
        utf8proc_int32_t scalar;
        utf8proc_ssize_t used = utf8proc_iterate(bytes + n, (utf8proc_ssize_t)(length - n > 4 ? 4 : length - n), &scalar);
        if (used <= 0) break;
        int width = terminal_scalar_width(t, (uint32_t)scalar);
        if (width != 1 && (width != 2 || col == edge)) break;
        TermCell *dst = row + col;
        if (dst[0].continuation || dst[0].width != 1 || dst[0].hyperlink != 0 ||
            terminal_composed_scalar(dst[0].scalar)) break;
        if (width == 2 && (dst[1].width != 1 || dst[1].continuation ||
                           dst[1].hyperlink != 0 || terminal_composed_scalar(dst[1].scalar))) break;
        utf8proc_int32_t next = state;
        if ((n != 0 || t->parser.grapheme_have_last) &&
            !utf8proc_grapheme_break_stateful(previous, scalar, &next)) break;
        previous = scalar;
        state = next;
        head.scalar = (uint32_t)scalar;
        head.width = (uint8_t)width;
        dst[0] = head;
        if (width == 2) dst[1] = tail;
        col = (uint16_t)(col + width);
        n += (size_t)used;
    }
    if (n == 0) return 0;
    t->parser.grapheme_state = state;
    t->parser.grapheme_last = head.scalar;
    t->parser.grapheme_have_last = true;
    t->parser.repeat_scalars[0] = head.scalar;
    t->parser.repeat_length = 1;
    t->parser.last_glyph_row = t->cursor.row;
    t->parser.last_glyph_column = (uint16_t)(col - head.width);
    t->parser.last_glyph_valid = true;
    t->wrap_pending = col > edge;
    t->cursor.column = col > edge ? edge : col;
    t->events |= TERM_EVENT_SCREEN_CHANGED | TERM_EVENT_CURSOR_CHANGED;
    return n;
}

void terminal_put_scalar(TermTerminal *terminal, uint32_t scalar)
{
    uint8_t set = terminal->gl_charset;
    if (terminal->single_shift != 0 && scalar < 0x80u) {
        set = terminal->single_shift;
        terminal->single_shift = 0;
    }
    uint8_t charset = terminal->gsets[set & 3u];
    if (charset == '0') {
        scalar = map_dec_special_graphics(scalar);
    }
    bool boundary = true;
    if (terminal->parser.grapheme_have_last &&
        (scalar >= 0x80u || terminal->parser.grapheme_last >= 0x80u)) {
        boundary = utf8proc_grapheme_break_stateful((utf8proc_int32_t)terminal->parser.grapheme_last,
                                                    (utf8proc_int32_t)scalar,
                                                    &terminal->parser.grapheme_state) != 0;
    }
    terminal->parser.grapheme_last = scalar;
    terminal->parser.grapheme_have_last = true;
    if (!boundary) {
        if (terminal_append_grapheme_scalar(terminal, scalar) &&
            terminal->parser.repeat_length != 0 &&
            terminal->parser.repeat_length < TERM_COMPOSED_MAX_SCALARS) {
            terminal->parser.repeat_scalars[terminal->parser.repeat_length++] = scalar;
        }
        return;
    }

    int width = terminal_scalar_width(terminal, scalar);
    if (width == 0) {
        terminal->parser.last_glyph_valid = false;
        terminal->parser.repeat_length = 0;
        return;
    }
    if (terminal->columns == 0 || terminal->rows == 0) {
        return;
    }

    uint16_t right_edge = terminal_right_edge(terminal);
    if (terminal->wrap_pending && (terminal->modes & TERM_MODE_AUTOWRAP) != 0) {
        terminal_wrap_return(terminal);
        terminal_line_feed(terminal);
        right_edge = terminal_right_edge(terminal);
    }

    if ((uint32_t)terminal->cursor.column + (uint32_t)width > (uint32_t)right_edge + 1u) {
        if ((terminal->modes & TERM_MODE_AUTOWRAP) == 0) {
            return;
        }
        terminal_wrap_return(terminal);
        terminal_line_feed(terminal);
        right_edge = terminal_right_edge(terminal);
        if ((uint32_t)terminal->cursor.column + (uint32_t)width > (uint32_t)right_edge + 1u) {
            return;
        }
    }

    if ((terminal->modes & TERM_MODE_INSERT) != 0) {
        grid_insert_cells(terminal, (uint16_t)width);
    }

    uint16_t row = terminal->cursor.row;
    uint16_t column = terminal->cursor.column;
    const TermCell existing = terminal->screen[terminal_index(terminal, row, column)];
    /* Overwriting any part of a wide-cell pair must erase the whole pair.
       Checking only the first target cell is insufficient: a wide write can
       also straddle the LEFT half of an existing pair with its continuation
       cell (e.g. narrow at col 0, wide pair at cols 1-2, then a wide write at
       col 0) — the orphaned continuation corrupts the cell model. Clearing
       the full affected span handles both directions. */
    if (width == 2) {
        uint16_t last = (uint16_t)(column + 1);
        bool overlap = existing.continuation || existing.width == 2;
        if (!overlap && last < terminal->columns) {
            const TermCell tail = terminal->screen[terminal_index(terminal, row, last)];
            overlap = tail.continuation || tail.width == 2;
        }
        if (overlap) {
            terminal_clear_range(terminal, row, column, last);
        }
    } else if (existing.continuation || existing.width == 2) {
        terminal_clear_cell(terminal, row, column);
    }

    TermCell cell = terminal->pen;
    cell.scalar = scalar;
    cell.width = (uint8_t)width;
    cell.continuation = false;
    cell.drawn = true;
    terminal_assign_cell(terminal, row, column, cell);

    if (width == 2) {
        TermCell continuation = terminal_blank_like(terminal);
        continuation.width = 0;
        continuation.continuation = true;
        continuation.drawn = true;
        terminal_assign_cell(terminal, row, (uint16_t)(column + 1), continuation);
    }

    terminal->parser.repeat_scalars[0] = scalar;
    terminal->parser.repeat_length = 1;
    terminal->parser.last_glyph_row = row;
    terminal->parser.last_glyph_column = column;
    terminal->parser.last_glyph_valid = true;

    if ((uint32_t)column + (uint32_t)width > (uint32_t)right_edge) {
        terminal->cursor.column = right_edge;
        terminal->wrap_pending = true;
    } else {
        terminal->cursor.column = (uint16_t)(column + (uint16_t)width);
        terminal->wrap_pending = false;
    }

    terminal->events |= TERM_EVENT_SCREEN_CHANGED | TERM_EVENT_CURSOR_CHANGED;
}
