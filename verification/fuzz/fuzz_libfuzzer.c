/* Coverage-guided fuzz target for the terminal core.
 *
 * Oracles layered into a single run:
 *  1. memory safety — ASan/UBSan instrument the whole core
 *  2. object invariants — term_validate_invariants after every operation
 *  3. chunk determinism — the same byte stream is fed to two terminals,
 *     one in a single write and one in fuzzer-chosen chunk sizes; final
 *     observable state must be identical (parser must be boundary-invariant)
 *  4. resize robustness — interleaved resizes driven by input bytes
 */
#include "core/term.h"

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>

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

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 4 || size > 8192) return 0;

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

    /* first 2 bytes drive resize dimensions applied mid-stream */
    uint16_t resize_columns = (uint16_t)(1u + data[0] % 160u);
    uint16_t resize_rows = (uint16_t)(1u + data[1] % 80u);
    const uint8_t *payload = data + 2;
    size_t payload_size = size - 2;
    size_t half = payload_size / 2;

    /* bulk terminal: write first half, resize, write rest — all in one call each */
    checked_write(bulk, payload, half);
    checked_resize(bulk, resize_columns, resize_rows);
    checked_write(bulk, payload + half, payload_size - half);

    /* chunked terminal: same operations but input split into irregular chunks */
    size_t position = 0;
    unsigned chunk_seed = size > 3 ? data[2] : 3;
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

    uint64_t hash_bulk = state_hash(bulk);
    uint64_t hash_chunked = state_hash(chunked);
    if (hash_bulk != hash_chunked) {
        /* chunk-boundary-dependent state: a real parser bug */
        abort();
    }

    term_free(bulk);
    term_free(chunked);
    return 0;
}
