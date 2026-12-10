/* AFL++ harness: reads the test case from stdin, drives the terminal core
   with the same layered oracle as the libFuzzer harness (ASan/UBSan memory
   safety, post-operation invariants, chunk-determinism differential). */
#include <stdio.h>
#include <stdint.h>
#include "core/term.h"

static uint64_t state_hash(const TermTerminal *terminal)
{
    uint64_t hash = 1469598103934665603ull;
    uint16_t columns = term_columns(terminal);
    uint16_t rows = term_rows(terminal);
    for (uint16_t row = 0; row < rows; row++) {
        for (uint16_t column = 0; column < columns; column++) {
            const TermCell *cell = term_cell_at(terminal, row, column);
            if (cell == NULL) continue;
            uint64_t v = (uint64_t)cell->scalar ^ ((uint64_t)cell->attrs << 20) ^
                         ((uint64_t)cell->width << 36) ^ ((uint64_t)cell->continuation << 40) ^
                         ((uint64_t)cell->drawn << 41) ^ ((uint64_t)cell->foreground << 8) ^
                         ((uint64_t)cell->background << 32) ^ ((uint64_t)cell->hyperlink << 48);
            hash = (hash ^ v) * 1099511628211ull;
        }
    }
    TermCellPoint cursor = term_cursor(terminal);
    hash = (hash ^ ((uint64_t)cursor.row << 16 | cursor.column)) * 1099511628211ull;
    hash = (hash ^ (uint64_t)term_modes(terminal)) * 1099511628211ull;
    hash = (hash ^ (uint64_t)term_scrollback_count(terminal)) * 1099511628211ull;
    return hash;
}

static void checked_write(TermTerminal *terminal, const uint8_t *data, size_t size)
{
    term_write(terminal, data, size);
    if (!term_validate_invariants(terminal)) {
        abort();
    }
}

static void checked_resize(TermTerminal *terminal, uint16_t columns, uint16_t rows)
{
    if (term_resize(terminal, columns, rows)) {
        if (!term_validate_invariants(terminal)) {
            abort();
        }
    }
}


int main(void)
{
    static uint8_t data[8192];
    size_t size = fread(data, 1, sizeof(data), stdin);
    if (size < 4) return 0;

    TermConfig config = {
        .columns = 40,
        .rows = 12,
        .max_columns = 160,
        .max_rows = 80,
        .scrollback_lines = 200,
    };
    TermError error = TERM_ERROR_NONE;
    TermTerminal *bulk = term_new(&config, &error);
    TermTerminal *chunked = term_new(&config, &error);
    if (bulk == NULL || chunked == NULL) abort();

    uint16_t resize_columns = (uint16_t)(1u + data[0] % 160u);
    uint16_t resize_rows = (uint16_t)(1u + data[1] % 80u);
    const uint8_t *payload = data + 2;
    size_t payload_size = size - 2;
    size_t half = payload_size / 2;

    checked_write(bulk, payload, half);
    checked_resize(bulk, resize_columns, resize_rows);
    checked_write(bulk, payload + half, payload_size - half);

    size_t position = 0;
    unsigned chunk_seed = data[2];
    while (position < half) {
        size_t chunk = 1u + (chunk_seed % 7u);
        if (chunk > half - position) chunk = half - position;
        checked_write(chunked, payload + position, chunk);
        position += chunk;
        chunk_seed = chunk_seed * 1103515245u + 12345u;
    }
    checked_resize(chunked, resize_columns, resize_rows);
    while (position < payload_size) {
        size_t chunk = 1u + (chunk_seed % 7u);
        if (chunk > payload_size - position) chunk = payload_size - position;
        checked_write(chunked, payload + position, chunk);
        position += chunk;
        chunk_seed = chunk_seed * 1103515245u + 12345u;
    }

    if (state_hash(bulk) != state_hash(chunked)) abort();

    term_free(bulk);
    term_free(chunked);
    return 0;
}
