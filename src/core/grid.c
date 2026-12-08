#include "core/core_internal.h"

#include <string.h>

size_t terminal_index(const TermTerminal *terminal, uint16_t row, uint16_t column)
{
    return (size_t)terminal->screen_order[row] * terminal->max_columns + column;
}

TermCell terminal_blank_like(const TermTerminal *terminal)
{
    TermCell cell = terminal->pen;
    cell.scalar = ' ';
    cell.width = 1;
    cell.continuation = false;
    return cell;
}


void terminal_clear_cell(TermTerminal *terminal, uint16_t row, uint16_t column)
{
    if (row >= terminal->rows || column >= terminal->columns) {
        return;
    }

    TermCell *cell = &terminal->screen[terminal_index(terminal, row, column)];
    if (cell->continuation && column > 0) {
        terminal->screen[terminal_index(terminal, row, (uint16_t)(column - 1))] = terminal_blank_like(terminal);
    } else if (cell->width == 2 && column + 1 < terminal->columns) {
        terminal->screen[terminal_index(terminal, row, (uint16_t)(column + 1))] = terminal_blank_like(terminal);
    }
    *cell = terminal_blank_like(terminal);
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
        terminal->screen[terminal_index(terminal, row, column)] = blank;
        if (column == UINT16_MAX) {
            break;
        }
    }
}

void terminal_clear_row(TermTerminal *terminal, uint16_t row)
{
    if (row >= terminal->rows) {
        return;
    }
    TermCell blank = terminal_blank_like(terminal);
    for (uint16_t column = 0; column < terminal->max_columns; column++) {
        terminal->screen[terminal_index(terminal, row, column)] = blank;
    }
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
            *cell = terminal_blank_like(terminal);
        }
    }
}

static uint16_t clamp_amount(uint16_t amount, uint16_t limit)
{
    return amount == 0 || amount > limit ? limit : amount;
}

static void copy_screen_row(TermTerminal *terminal, uint16_t destination, uint16_t source)
{
    memcpy(&terminal->screen[terminal_index(terminal, destination, 0)],
           &terminal->screen[terminal_index(terminal, source, 0)],
           (size_t)terminal->max_columns * sizeof(TermCell));
}

static void push_scrollback_row(TermTerminal *terminal, uint16_t row)
{
    if (terminal->scrollback_limit == 0) {
        return;
    }

    uint16_t slot;
    if (terminal->scrollback_count < terminal->scrollback_limit) {
        slot = (uint16_t)((terminal->scrollback_start + terminal->scrollback_count) % terminal->scrollback_limit);
        terminal->scrollback_count++;
    } else {
        slot = terminal->scrollback_start;
        terminal->scrollback_start = (uint16_t)((terminal->scrollback_start + 1) % terminal->scrollback_limit);
    }

    memcpy(&terminal->scrollback[(size_t)slot * terminal->max_columns],
           &terminal->screen[terminal_index(terminal, row, 0)],
           (size_t)terminal->max_columns * sizeof(TermCell));
    terminal->scrollback_length[slot] = terminal->columns;
    terminal->events |= TERM_EVENT_SCROLLBACK_CHANGED;
}

void grid_scroll_up(TermTerminal *terminal, uint16_t amount)
{
    uint16_t top = terminal->scroll_top;
    uint16_t bottom = terminal->scroll_bottom;
    uint16_t height = (uint16_t)(bottom - top + 1);
    amount = clamp_amount(amount, height);
    bool full_screen = top == 0 && bottom == terminal->rows - 1;

    if (full_screen) {
        for (uint16_t i = 0; i < amount; i++) {
            if (terminal->active_screen == TERM_SCREEN_NORMAL) {
                push_scrollback_row(terminal, i);
            }
        }
        uint16_t order[1024];
        for (uint16_t row = 0; row < terminal->rows; row++) {
            order[row] = terminal->screen_order[(uint16_t)((row + amount) % terminal->rows)];
        }
        for (uint16_t row = 0; row < terminal->rows; row++) {
            terminal->screen_order[row] = order[row];
        }
        for (uint16_t row = (uint16_t)(terminal->rows - amount); row < terminal->rows; row++) {
            terminal_clear_row(terminal, row);
        }
    } else {
        for (uint16_t i = 0; i < amount; i++) {
            for (uint16_t row = top; row < bottom; row++) {
                copy_screen_row(terminal, row, (uint16_t)(row + 1));
            }
            terminal_clear_row(terminal, bottom);
        }
    }
    terminal->events |= TERM_EVENT_SCREEN_CHANGED;
}

void grid_scroll_down(TermTerminal *terminal, uint16_t amount)
{
    uint16_t top = terminal->scroll_top;
    uint16_t bottom = terminal->scroll_bottom;
    uint16_t height = (uint16_t)(bottom - top + 1);
    amount = clamp_amount(amount, height);
    bool full_screen = top == 0 && bottom == terminal->rows - 1;

    if (full_screen) {
        uint16_t order[1024];
        for (uint16_t row = 0; row < terminal->rows; row++) {
            order[row] = terminal->screen_order[(uint16_t)((row + terminal->rows - amount) % terminal->rows)];
        }
        for (uint16_t row = 0; row < terminal->rows; row++) {
            terminal->screen_order[row] = order[row];
        }
        for (uint16_t row = 0; row < amount; row++) {
            terminal_clear_row(terminal, row);
        }
    } else {
        for (uint16_t i = 0; i < amount; i++) {
            for (uint16_t row = bottom; row > top; row--) {
                copy_screen_row(terminal, row, (uint16_t)(row - 1));
            }
            terminal_clear_row(terminal, top);
        }
    }
    terminal->events |= TERM_EVENT_SCREEN_CHANGED;
}

void grid_insert_lines(TermTerminal *terminal, uint16_t amount)
{
    if (terminal->cursor.row < terminal->scroll_top || terminal->cursor.row > terminal->scroll_bottom) {
        return;
    }
    uint16_t height = (uint16_t)(terminal->scroll_bottom - terminal->cursor.row + 1);
    amount = clamp_amount(amount, height);

    for (uint16_t i = 0; i < amount; i++) {
        for (uint16_t row = terminal->scroll_bottom; row > terminal->cursor.row; row--) {
            copy_screen_row(terminal, row, (uint16_t)(row - 1));
        }
        terminal_clear_row(terminal, terminal->cursor.row);
    }
    terminal->events |= TERM_EVENT_SCREEN_CHANGED;
}

void grid_delete_lines(TermTerminal *terminal, uint16_t amount)
{
    if (terminal->cursor.row < terminal->scroll_top || terminal->cursor.row > terminal->scroll_bottom) {
        return;
    }
    uint16_t height = (uint16_t)(terminal->scroll_bottom - terminal->cursor.row + 1);
    amount = clamp_amount(amount, height);

    for (uint16_t i = 0; i < amount; i++) {
        for (uint16_t row = terminal->cursor.row; row < terminal->scroll_bottom; row++) {
            copy_screen_row(terminal, row, (uint16_t)(row + 1));
        }
        terminal_clear_row(terminal, terminal->scroll_bottom);
    }
    terminal->events |= TERM_EVENT_SCREEN_CHANGED;
}

void grid_insert_cells(TermTerminal *terminal, uint16_t amount)
{
    uint16_t row = terminal->cursor.row;
    uint16_t column = terminal->cursor.column;
    uint16_t width = (uint16_t)(terminal->columns - column);
    amount = clamp_amount(amount, width);

    memmove(&terminal->screen[terminal_index(terminal, row, (uint16_t)(column + amount))],
            &terminal->screen[terminal_index(terminal, row, column)],
            (size_t)(terminal->columns - column - amount) * sizeof(TermCell));
    for (uint16_t i = 0; i < amount; i++) {
        terminal->screen[terminal_index(terminal, row, (uint16_t)(column + i))] = terminal_blank_like(terminal);
    }
    grid_normalize_wide_row(terminal, row);
    terminal->events |= TERM_EVENT_SCREEN_CHANGED;
}

void grid_delete_cells(TermTerminal *terminal, uint16_t amount)
{
    uint16_t row = terminal->cursor.row;
    uint16_t column = terminal->cursor.column;
    uint16_t width = (uint16_t)(terminal->columns - column);
    amount = clamp_amount(amount, width);

    memmove(&terminal->screen[terminal_index(terminal, row, column)],
            &terminal->screen[terminal_index(terminal, row, (uint16_t)(column + amount))],
            (size_t)(terminal->columns - column - amount) * sizeof(TermCell));
    terminal_clear_range(terminal, row, (uint16_t)(terminal->columns - amount), (uint16_t)(terminal->columns - 1));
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

void terminal_line_feed(TermTerminal *terminal)
{
    terminal->wrap_pending = false;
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

void terminal_carriage_return(TermTerminal *terminal)
{
    terminal->cursor.column = 0;
    terminal->wrap_pending = false;
    terminal->events |= TERM_EVENT_CURSOR_CHANGED;
}

void terminal_backspace(TermTerminal *terminal)
{
    if (terminal->cursor.column > 0) {
        terminal->cursor.column--;
    }
    terminal->wrap_pending = false;
    terminal->events |= TERM_EVENT_CURSOR_CHANGED;
}

void terminal_tab(TermTerminal *terminal)
{
    uint16_t next = (uint16_t)(terminal->columns - 1);
    for (uint16_t column = (uint16_t)(terminal->cursor.column + 1); column < terminal->columns; column++) {
        if (terminal_tab_stop_get(terminal, column)) {
            next = column;
            break;
        }
    }
    terminal->cursor.column = next;
    terminal->wrap_pending = false;
    terminal->events |= TERM_EVENT_CURSOR_CHANGED;
}

void terminal_put_scalar(TermTerminal *terminal, uint32_t scalar)
{
    uint8_t charset = terminal->shift_g1 ? terminal->g1_charset : terminal->g0_charset;
    if (charset == '0') {
        scalar = map_dec_special_graphics(scalar);
    }
    int width = term_unicode_width(scalar);
    if (width == 0) {
        return;
    }
    if (terminal->columns == 0 || terminal->rows == 0) {
        return;
    }

    if (terminal->wrap_pending && (terminal->modes & TERM_MODE_AUTOWRAP) != 0) {
        terminal_carriage_return(terminal);
        terminal_line_feed(terminal);
    }

    if (width == 2 && terminal->cursor.column + 1 >= terminal->columns) {
        if ((terminal->modes & TERM_MODE_AUTOWRAP) == 0) {
            return;
        }
        terminal_carriage_return(terminal);
        terminal_line_feed(terminal);
    }

    if ((terminal->modes & TERM_MODE_INSERT) != 0) {
        grid_insert_cells(terminal, (uint16_t)width);
    }

    uint16_t row = terminal->cursor.row;
    uint16_t column = terminal->cursor.column;
    terminal_clear_cell(terminal, row, column);

    TermCell cell = terminal->pen;
    cell.scalar = scalar;
    cell.width = (uint8_t)width;
    cell.continuation = false;
    terminal->screen[terminal_index(terminal, row, column)] = cell;

    if (width == 2) {
        TermCell continuation = terminal_blank_like(terminal);
        continuation.width = 0;
        continuation.continuation = true;
        terminal->screen[terminal_index(terminal, row, (uint16_t)(column + 1))] = continuation;
    }

    if (column + (uint16_t)width >= terminal->columns) {
        terminal->cursor.column = (uint16_t)(terminal->columns - 1);
        terminal->wrap_pending = true;
    } else {
        terminal->cursor.column = (uint16_t)(column + (uint16_t)width);
        terminal->wrap_pending = false;
    }

    terminal->events |= TERM_EVENT_SCREEN_CHANGED | TERM_EVENT_CURSOR_CHANGED;
}
