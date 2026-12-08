#include "core/term.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void print_cell(const TermCell *cell)
{
    if (cell->scalar >= 0x20 && cell->scalar < 0x7f) {
        putchar((int)cell->scalar);
    } else if (cell->continuation) {
        putchar('.');
    } else {
        printf("<U+%04X>", (unsigned)cell->scalar);
    }
}

int main(int argc, char **argv)
{
    uint16_t columns = argc > 1 ? (uint16_t)atoi(argv[1]) : 80;
    uint16_t rows = argc > 2 ? (uint16_t)atoi(argv[2]) : 24;
    if (columns == 0 || rows == 0 || columns > 200 || rows > 100) {
        fprintf(stderr, "usage: term-transcript [columns rows] < input\n");
        return 2;
    }

    TermConfig config = {
        .columns = columns,
        .rows = rows,
        .max_columns = 200,
        .max_rows = 100,
        .scrollback_lines = 1000,
    };
    TermError error = TERM_ERROR_NONE;
    TermTerminal *terminal = term_new(&config, &error);
    if (terminal == NULL) {
        fprintf(stderr, "term_new failed: %d\n", (int)error);
        return 1;
    }

    uint8_t buffer[4096];
    size_t length;
    while ((length = fread(buffer, 1, sizeof(buffer), stdin)) != 0) {
        term_write(terminal, buffer, length);
    }

    for (uint16_t row = 0; row < term_rows(terminal); row++) {
        uint16_t column = 0;
        while (column < term_columns(terminal)) {
            const TermCell *cell = term_cell_at(terminal, row, column);
            if (cell->scalar != ' ' || cell->continuation) {
                print_cell(cell);
            } else {
                putchar(' ');
            }
            column++;
        }
        putchar('\n');
    }

    TermCellPoint cursor = term_cursor(terminal);
    printf("cursor row=%u column=%u scrollback=%u\n",
           (unsigned)cursor.row,
           (unsigned)cursor.column,
           (unsigned)term_scrollback_count(terminal));
    term_free(terminal);
    return 0;
}
