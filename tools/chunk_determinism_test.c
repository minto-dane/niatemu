/* Property test: identical input fed as one block, byte-by-byte, and in
 * random chunks must produce byte-identical final terminal state:
 * cells, cursor, scrollback, modes, pending output. */
#include "core/term.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t hash_state(TermTerminal *terminal)
{
    uint64_t hash = 1469598103934665603ull;
    #define MIX(v) do { uint64_t x_ = 0; x_ = (v); hash ^= x_; hash *= 1099511628211ull; hash ^= hash >> 29; } while (0)

    uint16_t columns = term_columns(terminal);
    uint16_t rows = term_rows(terminal);
    for (uint16_t row = 0; row < rows; row++) {
        for (uint16_t column = 0; column < columns; column++) {
            const TermCell *cell = term_cell_at(terminal, row, column);
            if (cell == NULL) { MIX(0xdead); continue; }
            MIX(cell->scalar);
            MIX(cell->width);
            MIX(cell->continuation);
            MIX(cell->attrs);
            MIX(cell->hyperlink);
            MIX(cell->foreground);
            MIX(cell->background);
            uint32_t scalars[16];
            size_t count = term_cell_grapheme(terminal, cell, scalars, 16);
            MIX(count);
            for (size_t i = 0; i < count; i++) MIX(scalars[i]);
        }
    }
    TermCellPoint cursor = term_cursor(terminal);
    MIX(cursor.row);
    MIX(cursor.column);
    MIX(term_wrap_pending(terminal));
    TermCursorStyle mix_cursor_style = term_cursor_style(terminal);
    MIX((unsigned)mix_cursor_style);
    MIX(term_cursor_blink(terminal));
    MIX(term_scrollback_count(terminal));
    uint16_t sb_count = term_scrollback_count(terminal);
    uint16_t sb_rows = sb_count > 64 ? 64 : sb_count;
    for (uint16_t line = 0; line < sb_rows; line++) {
        for (uint16_t column = 0; column < columns; column++) {
            const TermCell *cell = term_scrollback_cell_at(terminal, line, column);
            if (cell == NULL) { MIX(0xbeef); continue; }
            MIX(cell->scalar);
            MIX(cell->attrs);
            MIX(cell->foreground);
            MIX(cell->background);
        }
    }
    MIX(term_kitty_keyboard_flags(terminal));
    MIX(term_synchronized_output(terminal));
    MIX(term_modify_other_keys(terminal));
    MIX(term_progress_state(terminal));
    MIX(term_progress_value(terminal));
    MIX(term_image_placement_count(terminal));
    /* pending response output must also match */
    uint8_t output[65536];
    size_t output_length = term_take_output(terminal, output, sizeof(output));
    MIX(output_length);
    for (size_t i = 0; i < output_length; i++) MIX(output[i]);
    char osc52[4096];
    size_t osc52_length = term_osc52_copy_text(terminal, osc52, sizeof(osc52));
    MIX(osc52_length);
    for (size_t i = 0; i < osc52_length && i < sizeof(osc52); i++) MIX((uint8_t)osc52[i]);
    #undef MIX
    return hash;
}

static TermTerminal *make_term(void)
{
    TermConfig config = {
        .columns = 50,
        .rows = 15,
        .max_columns = 100,
        .max_rows = 40,
        .scrollback_lines = 200,
    };
    TermError error = TERM_ERROR_NONE;
    return term_new(&config, &error);
}

/* splitmix64 deterministic chunk splitter — multiplication and right
   shifts only, so the mixing stays clear of even the pedantic
   unsigned-shift-base ubsan check */
static unsigned long long rng_state = 88172645463325252ull;
static unsigned rng_next(unsigned limit)
{
    rng_state += 0x9e3779b97f4a7c15ull;
    unsigned long long z = rng_state;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    z = z ^ (z >> 31);
    return (unsigned)(z % limit);
}

static int failures = 0;

static void check_scenario(const char *name, const uint8_t *input, size_t length)
{
    /* reference: single block */
    TermTerminal *reference = make_term();
    uint64_t reference_hash = 0;
    if (reference == NULL) { fprintf(stderr, "alloc failure\n"); failures++; return; }
    term_write(reference, input, length);
    reference_hash = hash_state(reference);
    term_free(reference);

    /* byte-by-byte */
    TermTerminal *bytewise = make_term();
    for (size_t i = 0; i < length; i++) {
        term_write(bytewise, input + i, 1);
    }
    uint64_t bytewise_hash = hash_state(bytewise);
    term_free(bytewise);

    /* random chunks (deterministic splits) */
    TermTerminal *chunked = make_term();
    size_t position = 0;
    rng_state = 88172645463325252ull;
    while (position < length) {
        size_t chunk = 1 + rng_next(37);
        if (chunk > length - position) chunk = length - position;
        term_write(chunked, input + position, chunk);
        position += chunk;
    }
    uint64_t chunked_hash = hash_state(chunked);
    term_free(chunked);

    if (reference_hash != bytewise_hash || reference_hash != chunked_hash) {
        fprintf(stderr, "FAIL %s: block=%016llx bytewise=%016llx chunked=%016llx\n",
                name, (unsigned long long)reference_hash,
                (unsigned long long)bytewise_hash, (unsigned long long)chunked_hash);
        failures++;
    } else {
        printf("PASS %s\n", name);
    }
}

int main(void)
{
    /* scenario 1: mixed plain text + newlines + scrollback production */
    {
        const char *text = "hello world\r\nsecond line\x1b[1;31mred\x1b[0m plain\r\n"
                           "line3 line4 line5 line6 line7 line8 line9 line10\r\n"
                           "more lines to force scrolling behaviour across the grid\r\n"
                           "abcdefghijklmnopqrstuvwxyz ABCDEFGHIJKLMNOPQRSTUVWXYZ 0123456789\r\n";
        check_scenario("plaintext+scroll", (const uint8_t *)text, strlen(text));
    }
    /* scenario 2: escape sequences split mid-sequence at every boundary */
    {
        const char *text = "abc\x1b[38;2;10;20;30mtruecolor\x1b[4:3m curly\x1b[0m\r\n"
                           "\x1b[?25l hidden\x1b[?25h visible\x1b[2J\x1b[H home";
        check_scenario("csi-splits", (const uint8_t *)text, strlen(text));
    }
    /* scenario 3: UTF-8 multibyte split across reads incl CJK + combining */
    {
        const char *text = "日本語テスト、結合文字: e\xcc\x81 zwj: \xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9 abc";
        check_scenario("utf8-cjk-combining", (const uint8_t *)text, strlen(text));
    }
    /* scenario 4: OSC sequences incl OSC8/52/133 split mid-string */
    {
        const char *text = "\x1b]8;;https://example.com\x07link\x1b]8;;\x07\r\n"
                           "\x1b]52;c;aGVsbG8=\x07"
                           "\x1b]133;A\x07prompt$ \x1b]133;B\x07cmd\r\n";
        check_scenario("osc-splits", (const uint8_t *)text, strlen(text));
    }
    /* scenario 5: DCS/apc/sixel-ish strings truncated+terminated */
    {
        const char *text = "\x1bPq#0;2;0;0;0#1;2;100;0;0#1~~@@vv@@~~\x1b\\"
                           "after sixel\r\n\x1b_Ga=T,f=32,s=1,v=1;AAAA\x1b\\kitty done\r\n";
        check_scenario("dcs-apc-splits", (const uint8_t *)text, strlen(text));
    }
    /* scenario 6: mode transitions + alt screen + sync output */
    {
        const char *text = "\x1b[?1049h alt screen content\r\n\x1b[?2026h sync batch \x1b[?2026l\r\n"
                           "more sync\x1b[?1049l back to main\r\n";
        check_scenario("altscreen-sync", (const uint8_t *)text, strlen(text));
    }
    /* scenario 7: kitty keyboard push/pop flags */
    {
        const char *text = "\x1b[>1u\x1b[>5u flags set\x1b[<u popped\x1b[=3;1u\r\n";
        check_scenario("kitty-keyboard", (const uint8_t *)text, strlen(text));
    }
    /* scenario 8: malformed/truncated inputs mid-split */
    {
        const uint8_t text[] = {
            'a', 0x1b, '[', '3', '8', ';', '2', ';', 0xff, 0x80, 0xc3, 'x',
            0x1b, ']', '5', '2', ';', 'c', ';', 0x1b, '\\', 'z',
            0xe6, 0x97, 0x1b, '[', 'm', 'q', 0x00, 0x07, 0x1b, 'P', '1', '|'
        };
        check_scenario("malformed-binary", text, sizeof(text));
    }

    if (failures != 0) {
        fprintf(stderr, "%d scenario(s) FAILED chunk determinism\n", failures);
        return 1;
    }
    printf("all chunk determinism scenarios passed\n");
    return 0;
}
