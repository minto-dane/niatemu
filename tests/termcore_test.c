#include "core/term.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(1); \
    } \
} while (0)

static TermTerminal *make_terminal(uint16_t columns, uint16_t rows)
{
    TermConfig config = {
        .columns = columns,
        .rows = rows,
        .max_columns = 160,
        .max_rows = 80,
        .scrollback_lines = 100,
    };
    TermError error = TERM_ERROR_NONE;
    TermTerminal *terminal = term_new(&config, &error);
    CHECK(error == TERM_ERROR_NONE);
    CHECK(terminal != NULL);
    return terminal;
}

static void write_text(TermTerminal *terminal, const char *text)
{
    CHECK(term_write(terminal, (const uint8_t *)text, strlen(text)) == strlen(text));
}

static void test_plain_text(void)
{
    TermTerminal *terminal = make_terminal(10, 4);
    write_text(terminal, "abc");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 'a');
    CHECK(term_cell_at(terminal, 0, 1)->scalar == 'b');
    CHECK(term_cell_at(terminal, 0, 2)->scalar == 'c');
    CHECK(term_cursor(terminal).row == 0);
    CHECK(term_cursor(terminal).column == 3);
    term_free(terminal);
}

static void test_newline_and_carriage_return(void)
{
    TermTerminal *terminal = make_terminal(10, 4);
    write_text(terminal, "ab\r\ncd\re");
    CHECK(term_cursor(terminal).row == 1);
    CHECK(term_cursor(terminal).column == 1);
    CHECK(term_cell_at(terminal, 1, 0)->scalar == 'e');
    CHECK(term_cell_at(terminal, 1, 1)->scalar == 'd');
    term_free(terminal);
}

static void test_csi_cursor_and_erase(void)
{
    TermTerminal *terminal = make_terminal(10, 4);
    write_text(terminal, "0123456789\x1b[2;4Hxyz");
    CHECK(term_cursor(terminal).row == 1);
    CHECK(term_cursor(terminal).column == 6);
    CHECK(term_cell_at(terminal, 1, 3)->scalar == 'x');
    write_text(terminal, "\x1b[K");
    CHECK(term_cell_at(terminal, 1, 6)->scalar == ' ');
    CHECK(term_cell_at(terminal, 1, 5)->scalar == 'z');
    write_text(terminal, "\x1b[2J");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == ' ');
    CHECK(term_cell_at(terminal, 1, 3)->scalar == ' ');
    term_free(terminal);
}

static void test_sgr_is_visible_in_written_cells(void)
{
    TermTerminal *terminal = make_terminal(10, 4);
    write_text(terminal, "\x1b[1;31mx\x1b[0my");
    const TermCell *x = term_cell_at(terminal, 0, 0);
    const TermCell *y = term_cell_at(terminal, 0, 1);
    CHECK((x->attrs & TERM_ATTR_BOLD) != 0);
    CHECK(x->foreground.kind == TERM_COLOR_INDEXED);
    CHECK(x->foreground.index == 1);
    CHECK((y->attrs & TERM_ATTR_BOLD) == 0);
    CHECK(y->foreground.kind == TERM_COLOR_DEFAULT);
    term_free(terminal);
}

static void test_scrollback_is_bounded(void)
{
    TermTerminal *terminal = make_terminal(8, 3);
    write_text(terminal, "a\nb\nc\nd\ne");
    CHECK(term_scrollback_count(terminal) > 0);
    CHECK(term_scrollback_count(terminal) <= 100);
    term_free(terminal);
}

static void test_wide_utf8(void)
{
    TermTerminal *terminal = make_terminal(6, 2);
    const uint8_t input[] = {0xe6, 0x97, 0xa5, 'x'};
    CHECK(term_write(terminal, input, sizeof(input)) == sizeof(input));
    const TermCell *wide = term_cell_at(terminal, 0, 0);
    CHECK(wide->scalar == 0x65e5);
    CHECK(wide->width == 2);
    CHECK(term_cell_at(terminal, 0, 1)->continuation);
    CHECK(term_cell_at(terminal, 0, 2)->scalar == 'x');
    term_free(terminal);
}

static void test_invalid_utf8_becomes_replacement(void)
{
    TermTerminal *terminal = make_terminal(6, 2);
    const uint8_t input[] = {0xff, 0xfe};
    CHECK(term_write(terminal, input, sizeof(input)) == sizeof(input));
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 0xfffdu);
    CHECK(term_cell_at(terminal, 0, 1)->scalar == 0xfffdu);
    term_free(terminal);
}

static void test_device_attributes_response(void)
{
    TermTerminal *terminal = make_terminal(6, 2);
    write_text(terminal, "\x1b[c");
    uint8_t output[64];
    size_t length = term_take_output(terminal, output, sizeof(output));
    CHECK(length == 7);
    CHECK(memcmp(output, "\x1b[?1;2c", 7) == 0);
    term_free(terminal);
}

static void test_resize_clamps_cursor(void)
{
    TermTerminal *terminal = make_terminal(20, 5);
    write_text(terminal, "\x1b[5;20H");
    CHECK(term_resize(terminal, 10, 3));
    CHECK(term_cursor(terminal).row == 2);
    CHECK(term_cursor(terminal).column == 9);
    CHECK(!term_resize(terminal, 200, 3));
    term_free(terminal);
}

static void test_resize_never_leaves_half_wide_glyph(void)
{
    TermTerminal *terminal = make_terminal(20, 4);
    write_text(terminal, "日日日日日");
    CHECK(term_validate_invariants(terminal));
    CHECK(term_resize(terminal, 7, 4));
    CHECK(term_validate_invariants(terminal));
    CHECK(!term_cell_at(terminal, 0, 6)->continuation);
    term_free(terminal);
}

static void test_insert_delete_cells_keep_wide_glyph_invariant(void)
{
    TermTerminal *terminal = make_terminal(10, 2);
    write_text(terminal, "日x");
    write_text(terminal, "\x1b[1;1H\x1b[@");
    CHECK(term_validate_invariants(terminal));
    write_text(terminal, "\x1b[1;1H\x1b[P");
    CHECK(term_validate_invariants(terminal));
    term_free(terminal);
}

static void test_scrollback_preserves_oldest_visible_lines(void)
{
    TermTerminal *terminal = make_terminal(8, 3);
    write_text(terminal, "a\r\nb\r\nc\r\nd\r\ne");
    CHECK(term_scrollback_count(terminal) >= 2);
    CHECK(term_scrollback_cell_at(terminal, 0, 0)->scalar == 'a');
    CHECK(term_scrollback_cell_at(terminal, 1, 0)->scalar == 'b');
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 'c');
    CHECK(term_cell_at(terminal, 1, 0)->scalar == 'd');
    CHECK(term_cell_at(terminal, 2, 0)->scalar == 'e');
    term_free(terminal);
}

static void test_alternate_screen_preserves_normal_screen(void)
{
    TermTerminal *terminal = make_terminal(10, 4);
    write_text(terminal, "normal");
    write_text(terminal, "\x1b[?1049h");
    CHECK(term_screen(terminal) == TERM_SCREEN_ALTERNATE);
    CHECK(term_cell_at(terminal, 0, 0)->scalar == ' ');
    write_text(terminal, "alt");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 'a');
    write_text(terminal, "\x1b[?1049l");
    CHECK(term_screen(terminal) == TERM_SCREEN_NORMAL);
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 'n');
    CHECK(term_cell_at(terminal, 0, 5)->scalar == 'l');
    term_free(terminal);
}

static void test_alternate_screen_does_not_write_scrollback(void)
{
    TermTerminal *terminal = make_terminal(8, 3);
    write_text(terminal, "\x1b[?1049h");
    write_text(terminal, "a\r\nb\r\nc\r\nd\r\ne");
    CHECK(term_validate_invariants(terminal));
    CHECK(term_scrollback_count(terminal) == 0);
    write_text(terminal, "\x1b[?1049l");
    term_free(terminal);
}

static void test_1049_restores_saved_cursor(void)
{
    TermTerminal *terminal = make_terminal(10, 4);
    write_text(terminal, "ab");
    TermCellPoint before = term_cursor(terminal);
    write_text(terminal, "\x1b[?1049h");
    write_text(terminal, "\x1b[4;9H");
    write_text(terminal, "\x1b[?1049l");
    CHECK(term_cursor(terminal).row == before.row);
    CHECK(term_cursor(terminal).column == before.column);
    term_free(terminal);
}

static void test_1047_exit_clears_alternate_screen(void)
{
    TermTerminal *terminal = make_terminal(10, 4);
    write_text(terminal, "\x1b[?1047h");
    write_text(terminal, "dirty");
    write_text(terminal, "\x1b[?1047l");
    write_text(terminal, "\x1b[?1047h");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == ' ');
    write_text(terminal, "\x1b[?1047l");
    term_free(terminal);
}

static void test_autowrap_can_be_disabled(void)
{
    TermTerminal *terminal = make_terminal(4, 2);
    write_text(terminal, "\x1b[?7l");
    write_text(terminal, "abcdxy");
    CHECK(term_validate_invariants(terminal));
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 'a');
    CHECK(term_cell_at(terminal, 0, 3)->scalar == 'y');
    CHECK(term_cell_at(terminal, 1, 0)->scalar == ' ');
    write_text(terminal, "\x1b[?7h");
    term_free(terminal);
}

int main(void)
{
    test_plain_text();
    test_newline_and_carriage_return();
    test_csi_cursor_and_erase();
    test_sgr_is_visible_in_written_cells();
    test_scrollback_is_bounded();
    test_wide_utf8();
    test_invalid_utf8_becomes_replacement();
    test_device_attributes_response();
    test_resize_clamps_cursor();
    test_resize_never_leaves_half_wide_glyph();
    test_insert_delete_cells_keep_wide_glyph_invariant();
    test_scrollback_preserves_oldest_visible_lines();
    test_alternate_screen_preserves_normal_screen();
    test_alternate_screen_does_not_write_scrollback();
    test_1049_restores_saved_cursor();
    test_1047_exit_clears_alternate_screen();
    test_autowrap_can_be_disabled();
    puts("termcore behavior tests passed");
    return 0;
}
