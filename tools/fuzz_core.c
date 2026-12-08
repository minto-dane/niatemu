#include "core/term.h"

#include <stdio.h>
#include <stdlib.h>

int main(void)
{
    TermConfig config = {
        .columns = 40,
        .rows = 12,
        .max_columns = 160,
        .max_rows = 80,
        .scrollback_lines = 200,
    };
    TermError error = TERM_ERROR_NONE;
    TermTerminal *terminal = term_new(&config, &error);
    if (terminal == NULL) {
        return 2;
    }

    uint8_t buffer[1024];
    size_t length;
    while ((length = fread(buffer, 1, sizeof(buffer), stdin)) != 0) {
        term_write(terminal, buffer, length);
        if (!term_validate_invariants(terminal)) {
            fprintf(stderr, "terminal invariant violation\n");
            term_free(terminal);
            return 1;
        }
    }

    for (unsigned i = 0; i < 16; i++) {
        uint16_t columns = (uint16_t)(1 + (i * 37u) % 160u);
        uint16_t rows = (uint16_t)(1 + (i * 11u) % 80u);
        if (!term_resize(terminal, columns, rows)) {
            continue;
        }
        if (!term_validate_invariants(terminal)) {
            fprintf(stderr, "terminal resize invariant violation\n");
            term_free(terminal);
            return 1;
        }
    }

    term_free(terminal);
    return 0;
}
