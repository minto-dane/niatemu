/* adversarial edge-case sweep: resize/reflow/wide-char/scroll interactions */
#include "core/term.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)
#define INV(t) do { if (!term_validate_invariants(t)) { \
    fprintf(stderr, "FAIL %s:%d: invariant violation\n", __FILE__, __LINE__); failures++; } } while (0)

static TermTerminal *make_term(uint16_t columns, uint16_t rows)
{
    TermConfig config = {
        .columns = columns, .rows = rows,
        .max_columns = 200, .max_rows = 100,
        .scrollback_lines = 100,
    };
    TermError error = TERM_ERROR_NONE;
    return term_new(&config, &error);
}

static void write_text(TermTerminal *terminal, const char *text)
{
    term_write(terminal, (const uint8_t *)text, strlen(text));
}

/* wide char exactly at right margin with wrap pending, then resize narrower */
static void test_wide_at_margin_then_resize(void)
{
    TermTerminal *terminal = make_term(10, 5);
    write_text(terminal, "abcdefghi\xe6\x97\xa5"); /* 9 ascii + wide at col 9 (last) */
    INV(terminal);
    write_text(terminal, "x"); /* forces wrap decision */
    INV(terminal);
    (void)term_resize(terminal, 5, 5); /* reflow narrower */
    INV(terminal);
    (void)term_resize(terminal, 40, 5); /* reflow wider */
    INV(terminal);
    term_free(terminal);
}

/* wide char split across scroll region boundary during vertical scroll */
static void test_wide_split_at_scroll_boundary(void)
{
    TermTerminal *terminal = make_term(10, 5);
    write_text(terminal, "\x1b[2;4r"); /* scroll region rows 2-4 */
    write_text(terminal, "\x1b[4;1H"); /* cursor row 4 */
    write_text(terminal, "12345678\xe6\x97\xa5"); /* wide at columns 9-10 of row 4 */
    INV(terminal);
    write_text(terminal, "\x1b[2;1H\x1bM"); /* reverse index at top of region: scroll down */
    INV(terminal);
    write_text(terminal, "\x1b[4;1H\n"); /* scroll up inside region */
    INV(terminal);
    term_free(terminal);
}

/* huge CSI params must not overflow into destructive behavior */
static void test_huge_params(void)
{
    TermTerminal *terminal = make_term(10, 5);
    write_text(terminal, "\x1b[65535;65535H"); /* huge cursor position: clamped */
    INV(terminal);
    TermCellPoint cursor = term_cursor(terminal);
    CHECK(cursor.row < 5 && cursor.column < 10);
    write_text(terminal, "\x1b[99999999999999999999;1H"); /* param overflow digits */
    INV(terminal);
    write_text(terminal, "\x1b[1000000S"); /* huge scroll up */
    INV(terminal);
    write_text(terminal, "\x1b[1000000@"); /* huge insert char */
    INV(terminal);
    term_free(terminal);
}

/* grapheme cluster: base + combining at margin, backspace, deletion */
static void test_grapheme_at_margin(void)
{
    TermTerminal *terminal = make_term(10, 5);
    write_text(terminal, "abcdefghi" "e\xcc\x81"); /* e+combining acute at col 9 */
    INV(terminal);
    write_text(terminal, "\x1b[D\x1b[P"); /* cursor left, delete char */
    INV(terminal);
    write_text(terminal, "\x7f"); /* backspace */
    INV(terminal);
    term_free(terminal);
}

/* resize to 1x1 and back — degenerate dimensions */
static void test_degenerate_resize(void)
{
    TermTerminal *terminal = make_term(10, 5);
    write_text(terminal, "some content here\r\nsecond line");
    (void)term_resize(terminal, 1, 1);
    INV(terminal);
    write_text(terminal, "abc");
    INV(terminal);
    (void)term_resize(terminal, 80, 24);
    INV(terminal);
    term_free(terminal);
}

/* scroll region with margins + linefeed at bottom margin edge */
static void test_margins_scroll_edge(void)
{
    TermTerminal *terminal = make_term(10, 5);
    write_text(terminal, "\x1b[?69h"); /* DECLRMM enable */
    write_text(terminal, "\x1b[3;8s");  /* left/right margins 3-8 */
    write_text(terminal, "\x1b[2;4r"); /* top/bottom margins 2-4 */
    write_text(terminal, "\x1b[4;8H"); /* bottom-right of region */
    write_text(terminal, "Z\n");       /* wrap+scroll interaction */
    INV(terminal);
    term_free(terminal);
}

/* OSC string state does not leak: unterminated OSC then CSI must not
   treat the CSI as OSC content forever */
static void test_unterminated_osc_recovery(void)
{
    TermTerminal *terminal = make_term(10, 5);
    write_text(terminal, "\x1b]8;;https://example.com"); /* unterminated OSC8 */
    write_text(terminal, "\x1b\\");                       /* terminate */
    write_text(terminal, "link");
    INV(terminal);
    write_text(terminal, "\x1b]52;c;aaaa"); /* unterminated OSC52 */
    write_text(terminal, "\x1b[1m");        /* CSI arrives mid-OSC: implementation-defined but must not crash */
    write_text(terminal, "\x1b\\");
    INV(terminal);
    term_free(terminal);
}

/* rapid resize storm interleaved with writes */
static void test_resize_write_storm(void)
{
    TermTerminal *terminal = make_term(10, 5);
    const char *text = "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e ab\x1b[1;31mcd\x1b[0m\r\n";
    for (unsigned i = 0; i < 30; i++) {
        write_text(terminal, text);
        uint16_t columns = (uint16_t)(1 + (i * 13u) % 60u);
        uint16_t rows = (uint16_t)(1 + (i * 7u) % 30u);
        (void)term_resize(terminal, columns, rows);
        INV(terminal);
    }
    term_free(terminal);
}

/* cursor save/restore across alt screen transitions */
static void test_cursor_save_altscreen(void)
{
    TermTerminal *terminal = make_term(10, 5);
    write_text(terminal, "\x1b[3;5H\x1b" "7"); /* save cursor at 3,5 */
    write_text(terminal, "\x1b[?1049h");       /* alt screen */
    write_text(terminal, "\x1b[1;1H");         /* move */
    write_text(terminal, "\x1b[?1049l");       /* back */
    write_text(terminal, "\x1b" "8");          /* restore */
    INV(terminal);
    term_free(terminal);
}

/* zero-width joiner emoji sequences split across cells at margin */
static void test_zwj_emoji_at_margin(void)
{
    TermTerminal *terminal = make_term(10, 5);
    write_text(terminal, "abcdefgh");
    /* family emoji ZWJ sequence: wide grapheme at cols 9-10 */
    write_text(terminal, "\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9");
    INV(terminal);
    write_text(terminal, "xy"); /* overflow past end */
    INV(terminal);
    term_free(terminal);
}

int main(void)
{
    test_wide_at_margin_then_resize();
    test_wide_split_at_scroll_boundary();
    test_huge_params();
    test_grapheme_at_margin();
    test_degenerate_resize();
    test_margins_scroll_edge();
    test_unterminated_osc_recovery();
    test_resize_write_storm();
    test_cursor_save_altscreen();
    test_zwj_emoji_at_margin();
    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("all edge case tests passed\n");
    return 0;
}
