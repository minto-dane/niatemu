#include "core/input.h"
#include "core/core_internal.h"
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

/* Compare batched writes against the byte dispatcher, including transitions
   that consume the last glyph or transfer ownership out of a recycled row. */
static void test_run_boundaries(void)
{
    TermConfig config = {.columns = 11, .rows = 5, .max_columns = 16, .max_rows = 8,
                         .scrollback_lines = 5};
    TermTerminal *bulk = term_new(&config, NULL);
    TermTerminal *scalar = term_new(&config, NULL);
    CHECK(bulk != NULL && scalar != NULL);
    const char *const inputs[] = {
        "abcdefghijk", "\xcc\x81", "nop\x1b[3b", "界語\rABCD", "\r1234\xe2", "\x82\xac",
        "\x1b[?7lABCDEFGHIJKLMNO\x1b[?7h", "\x1b(0lqkx\x1b(Btest",
        "\x1b[4hxyz\x1b[4l", "\x1b[?69h\x1b[3;8s\rMNOPQRSTUVWXYZ\x1b[?69l",
        "\x1b[2;4r\x1b[3;1H\x1b[2Labc\x1b[M\x1b[S\x1b[2T\x1b[r",
        "\x1b]8;;https://example.org\x1b\\linked\x1b]8;;\x1b\\\r\n",
        "abcde\xcc\x81\r\n", "abcde\xcc\x81\r\n", "\x1b[32mgreen\x1b[0m\r\n",
        "\x1b[?1049hfirst\r\nsecond\r\nthird\r\nfourth\r\nfifth\r\nsixth\x1b[?1049l",
        "AAA\r\nBBB\r\nCCC\r\nDDD\r\nEEE\r\nFFF\r\nGGG\r\nHHH\r\nIII\r\nJJJ\r\n",
        "abcdefghijklmnop\r\nabcdefghijklmnop\r\nabcdefghijklmnop\r\nabcdefghijklmnop\r\n",
        "abcdefghijklmnop\r\nabcdefghijklmnop\r\nabcdefghijklmnop\r\nabcdefghijklmnop\r\n",
        "abcdefghijklmnop\r\nabcdefghijklmnop\r\nabc", "defghijklmnop\r", "\nabcdefghijklmnop\r\n",
        "abcdefghijklmn", "oQ\r\n\x1b[4b", "\x1b[3Jclear\r\n",
        "e\xcc\x81界🙂\r\ne\xcc\x81界🙂\r\ne\xcc\x81界🙂\r\ne\xcc\x81界🙂\r\ne\xcc\x81界🙂\r\n",
        "e\xcc\x81界🙂\r\ne\xcc\x81界🙂\r\ne\xcc\x81界🙂\r\ne\xcc\x81界🙂\r\ne\xcc\x81界🙂\r\n",
        "e\xcc\x81界🙂\r\ne\xcc\x81界🙂\r\ne\xcc\x81界🙂\r\ne\xcc", "\x81界🙂\r\n\x1b[2b",
        "0123456789界\r\n0123456789界\r\n0123456789界\r\n0123456789界\r\n",
        "0123456789界\r\n0123456789界\r\n0123456789界\r\n0123456789界\r\n",
        "0123456789界\r\n0123456789界\r\n0123456789界\r\n0123456789語\r\n",
        "00000000A\r\n00000000B\r\n00000000C\r\n10000000C\r\n10000000C\r\n\x1b[2b",
        "111111111\r\n211111111\r\n311111111\r\n41111111\t\r\n511111111\r\n",
        "abc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\n",
        "abc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabd\r\n",
        "\x1b[31mabc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\n",
        "abc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\nabc\r\na",
        "bc\r\n\x1b[0m\x1b]133;A\x07\x1b]133;C\x07xyz\r\nxyz\r\n\x1b]133;D\x07",
        "xyz\r\nxyz\r\nxyz\r\nxyz\r\nxyz\r\nxyz\r\nxyz\r\nxyz\r\nxyz\r\nxyz\r\nxyz\r\nxyz\r\nxyz\r\n",
        "00 café\r\n01 café\r\n02 café\r\n03 café\r\n04 café\r\n",
        "00 かな語\r\n01 かな語\r\n02 かな語\r\n03 かな語\r\n\x1b[2b",
        "10 é👩‍💻\r\n11 é👩‍💻\r\n12 é👩‍💻\r\n13 é👩‍💻\r\n\x1b[2b",
        "00 हिन्दी\r\n01 हिन्दी\r\n02 हिन्दी\r\n03 हिन्दी\r\n",
        "한국어中文🙂\r\nПривет κόσμε\r\nالعربية عَرَبِيّ\r\n",
        "カタカナ", "\xe3\x82", "\x99", "가각", "\x1b[3b",
        "\xd8\x80漢字\xef\xb8\x8f🇫🇷🇺🇦\r\n\x1b[?7l漢字漢字漢字\x1b[?7h",
        "abc\xed\xa0\x80\xef\xbf\xbf\xf0\x80\x80\x80\xff\xf4\x90\x80\x80",
        "\x1b[4h汉字テスト\x1b[4l\x1b]8;;https://example.org\x1b\\다국어\x1b]8;;\x1b\\",
        "\x1b[31mÉté 東京 서울\x1b[0m\r\n",
    };
    for (size_t i = 0; i < sizeof(inputs) / sizeof(inputs[0]); i++) {
        write_text(bulk, inputs[i]);
        for (const char *p = inputs[i]; *p != '\0'; p++) terminal_parser_byte(scalar, (uint8_t)*p);
        CHECK(term_validate_invariants(bulk) && term_validate_invariants(scalar));
        CHECK(term_cursor(bulk).row == term_cursor(scalar).row);
        CHECK(term_cursor(bulk).column == term_cursor(scalar).column);
        CHECK(term_wrap_pending(bulk) == term_wrap_pending(scalar));
        CHECK(term_take_events(bulk) == term_take_events(scalar));
        CHECK(term_scrollback_count(bulk) == term_scrollback_count(scalar));
        CHECK(term_scrollback_epoch(bulk) == term_scrollback_epoch(scalar));
        CHECK(term_prompt_mark_count(bulk) == term_prompt_mark_count(scalar));
        for (uint16_t mark = 0; mark < term_prompt_mark_count(bulk); mark++)
            CHECK(term_prompt_mark(bulk, mark) == term_prompt_mark(scalar, mark));
        uint32_t start_a = 0, end_a = 0, start_b = 0, end_b = 0;
        CHECK(term_last_command_output_range(bulk, &start_a, &end_a) ==
              term_last_command_output_range(scalar, &start_b, &end_b));
        CHECK(start_a == start_b && end_a == end_b);
        for (uint16_t row = 0; row < term_scrollback_count(bulk) + config.rows; row++) {
            CHECK(term_logical_row_wrapped(bulk, row) == term_logical_row_wrapped(scalar, row));
            for (uint16_t col = 0; col < config.columns; col++) {
                uint16_t count = term_scrollback_count(bulk);
                const TermCell *x = row < count ? term_scrollback_cell_at(bulk, row, col)
                                               : term_cell_at(bulk, (uint16_t)(row - count), col);
                const TermCell *y = row < count ? term_scrollback_cell_at(scalar, row, col)
                                               : term_cell_at(scalar, (uint16_t)(row - count), col);
                CHECK(x->attrs == y->attrs && x->foreground == y->foreground && x->background == y->background);
                CHECK(x->width == y->width && x->continuation == y->continuation && x->drawn == y->drawn);
            }
            uint8_t a[512], b[512];
            size_t n = term_line_copy_text(bulk, row, a, sizeof(a));
            CHECK(n <= sizeof(a) && n == term_line_copy_text(scalar, row, b, sizeof(b)));
            CHECK(memcmp(a, b, n) == 0);
        }
    }
    CHECK(term_resize(bulk, 7, 4) && term_resize(scalar, 7, 4));
    write_text(bulk, "abc\r\n");
    for (const char *p = "abc\r\n"; *p != '\0'; p++) terminal_parser_byte(scalar, (uint8_t)*p);
    CHECK(term_validate_invariants(bulk) && term_validate_invariants(scalar));
    CHECK(term_scrollback_epoch(bulk) == term_scrollback_epoch(scalar));
    for (uint16_t row = 0; row < 4; row++) {
        for (uint16_t col = 0; col < 7; col++)
            CHECK(term_cell_at(bulk, row, col)->scalar == term_cell_at(scalar, row, col)->scalar);
    }
    term_free(scalar);
    term_free(bulk);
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
    TermColor x_color = term_color_unpack(x->foreground);
    CHECK(x_color.kind == TERM_COLOR_INDEXED);
    CHECK(x_color.index == 1);
    CHECK((y->attrs & TERM_ATTR_BOLD) == 0);
    CHECK(term_color_unpack(y->foreground).kind == TERM_COLOR_DEFAULT);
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

static void test_osc52_stores_bounded_validated_clipboard_request(void)
{
    TermTerminal *terminal = make_terminal(10, 2);
    write_text(terminal, "\x1b]52;cp;aGVsbG8=\x07");
    CHECK((term_take_events(terminal) & TERM_EVENT_OSC52) != 0);
    CHECK(term_osc52_targets(terminal) == (TERM_OSC52_TARGET_CLIPBOARD | TERM_OSC52_TARGET_PRIMARY));
    char text[16];
    CHECK(term_osc52_copy_text(terminal, text, sizeof(text)) == 5);
    CHECK(strcmp(text, "hello") == 0);
    term_free(terminal);
}

static void test_osc52_rejects_invalid_base64_utf8_and_queries(void)
{
    TermTerminal *terminal = make_terminal(10, 2);
    write_text(terminal, "\x1b]52;c;!!!!\x07");
    CHECK((term_take_events(terminal) & TERM_EVENT_OSC52) == 0);
    write_text(terminal, "\x1b]52;c;/w==\x07");
    CHECK((term_take_events(terminal) & TERM_EVENT_OSC52) == 0);
    write_text(terminal, "\x1b]52;c;?\x07");
    CHECK((term_take_events(terminal) & TERM_EVENT_OSC52) == 0);
    term_free(terminal);
}

static void test_ecma_horizontal_vertical_position_aliases(void)
{
    TermTerminal *terminal = make_terminal(10, 6);
    write_text(terminal, "\x1b[3;4H\x1b[2`");
    CHECK(term_cursor(terminal).row == 2);
    CHECK(term_cursor(terminal).column == 1);
    write_text(terminal, "\x1b[2a");
    CHECK(term_cursor(terminal).column == 3);
    write_text(terminal, "\x1b[3d");
    CHECK(term_cursor(terminal).row == 2);
    CHECK(term_cursor(terminal).column == 3);
    write_text(terminal, "\x1b[2e");
    CHECK(term_cursor(terminal).row == 4);
    CHECK(term_cursor(terminal).column == 3);
    term_free(terminal);
}

static void test_stream_rectangle_attributes_wrap_and_skip_undrawn_cells(void)
{
    TermTerminal *terminal = make_terminal(6, 3);
    write_text(terminal, "AB\r\nCD");
    write_text(terminal, "\x1b[1;1;2;2;1$r");
    for (uint16_t column = 0; column < 2; column++) {
        CHECK((term_cell_at(terminal, 0, column)->attrs & TERM_ATTR_BOLD) != 0);
        CHECK((term_cell_at(terminal, 1, column)->attrs & TERM_ATTR_BOLD) != 0);
    }
    const TermCell *undrawn = term_cell_at(terminal, 0, 2);
    CHECK(!undrawn->drawn);
    CHECK((undrawn->attrs & TERM_ATTR_BOLD) == 0);
    CHECK(term_validate_invariants(terminal));
    term_free(terminal);
}

static void test_exact_rectangle_attributes_fill_undrawn_cells(void)
{
    TermTerminal *terminal = make_terminal(6, 2);
    write_text(terminal, "A");
    write_text(terminal, "\x1b[2*x\x1b[1;2;1;2;1$r");
    const TermCell *filled = term_cell_at(terminal, 0, 1);
    CHECK(filled->drawn);
    CHECK(filled->scalar == ' ');
    CHECK((filled->attrs & TERM_ATTR_BOLD) != 0);
    CHECK((term_cell_at(terminal, 0, 0)->attrs & TERM_ATTR_BOLD) == 0);
    CHECK(term_validate_invariants(terminal));
    term_free(terminal);
}

static void test_repeat_preceding_graphic(void)
{
    TermTerminal *terminal = make_terminal(10, 2);
    write_text(terminal, "A\x1b[1C\x1b[2b");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 'A');
    CHECK(term_cell_at(terminal, 0, 1)->scalar == ' ');
    CHECK(term_cell_at(terminal, 0, 2)->scalar == 'A');
    CHECK(term_cell_at(terminal, 0, 3)->scalar == 'A');
    CHECK(term_cursor(terminal).column == 4);
    term_free(terminal);
}

static void test_repeat_preceding_grapheme_cluster(void)
{
    TermTerminal *terminal = make_terminal(10, 2);
    write_text(terminal, "e\xcc\x81\x1b[2b");
    uint32_t scalars[4];
    for (uint16_t column = 0; column < 3; column++) {
        size_t length = term_cell_grapheme(terminal, term_cell_at(terminal, 0, column), scalars, 4);
        CHECK(length == 2);
        CHECK(scalars[0] == 'e');
        CHECK(scalars[1] == 0x301u);
    }
    CHECK(term_cursor(terminal).column == 3);
    CHECK(term_validate_invariants(terminal));
    term_free(terminal);
}

static void test_device_attributes_response(void)
{
    TermTerminal *terminal = make_terminal(6, 2);
    write_text(terminal, "\x1b[c");
    uint8_t output[64];
    size_t length = term_take_output(terminal, output, sizeof(output));
    const char expected[] = "\x1b[?62;6;21;22;28c";
    CHECK(length == strlen(expected));
    CHECK(memcmp(output, expected, length) == 0);
    write_text(terminal, "\x1b[>c");
    length = term_take_output(terminal, output, sizeof(output));
    CHECK(memcmp(output, "\x1b[>1;1;0c", length) == 0);
    write_text(terminal, "\x1b[=c");
    length = term_take_output(terminal, output, sizeof(output));
    CHECK(memcmp(output, "\x1bP!|00000000\x1b\\", length) == 0);
    term_free(terminal);
}

static void collect_visible_terminal_text(TermTerminal *terminal, char *destination, size_t capacity)
{
    size_t used = 0;
    uint16_t lines = (uint16_t)(term_scrollback_count(terminal) + term_rows(terminal));
    for (uint16_t line = 0; line < lines; line++) {
        char fragment[1024];
        size_t length = term_line_copy_text(terminal, line, (uint8_t *)fragment, sizeof(fragment));
        if (length >= sizeof(fragment)) length = sizeof(fragment) - 1u;
        for (size_t i = 0; i < length && used + 1u < capacity; i++) {
            if (fragment[i] != ' ') destination[used++] = fragment[i];
        }
    }
    destination[used] = '\0';
}

static void test_sgr21_double_underline(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    write_text(terminal, "\x1b[21mD");
    CHECK((term_cell_at(terminal, 0, 0)->attrs & TERM_ATTR_UNDERLINE_DOUBLE) != 0);
    write_text(terminal, "\x1b[24mS");
    CHECK((term_cell_at(terminal, 1, 0)->attrs & TERM_ATTR_UNDERLINE_DOUBLE) == 0);
    term_free(terminal);
}

static void test_overline_sgr_attribute(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    write_text(terminal, "\x1b[53mO");
    const TermCell *cell = term_cell_at(terminal, 0, 0);
    CHECK(cell != NULL && (cell->attrs & TERM_ATTR_OVERLINE) != 0);
    write_text(terminal, "\x1b[55mX");
    cell = term_cell_at(terminal, 1, 0);
    CHECK(cell != NULL && (cell->attrs & TERM_ATTR_OVERLINE) == 0);
    term_free(terminal);
}

static void test_shell_integration_prompt_marks(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    CHECK(term_prompt_mark_count(terminal) == 0);
    write_text(terminal, "\x1b]133;A\x07");
    CHECK(term_prompt_mark_count(terminal) == 1);
    CHECK(term_prompt_mark(terminal, 0) == 0);
    write_text(terminal, "one\ntwo\x1b]133;A\x07");
    CHECK(term_prompt_mark_count(terminal) == 2);
    CHECK(term_prompt_mark(terminal, 1) == 1);
    write_text(terminal, "\x1b]133;A\x07");
    CHECK(term_prompt_mark_count(terminal) == 2);
    term_free(terminal);
}

static void test_desktop_notifications(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    write_text(terminal, "\x1b]9;build finished\x07");
    CHECK((term_take_events(terminal) & TERM_EVENT_NOTIFICATION) != 0);
    char text[256];
    (void)term_notification_copy_text(terminal, text, sizeof(text));
    CHECK(strcmp(text, "build finished") == 0);
    write_text(terminal, "\x1b]777;notify;tests;passed\x07");
    (void)term_notification_copy_text(terminal, text, sizeof(text));
    CHECK(strcmp(text, "tests;passed") == 0);
    write_text(terminal, "\x1b]9;bad\x1btext\x07");
    (void)term_notification_copy_text(terminal, text, sizeof(text));
    CHECK(strcmp(text, "badtext") == 0);
    term_free(terminal);
}

static void test_osc7_working_directory(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    write_text(terminal, "\x1b]7;file://localhost/home/user/my%20project\x07");
    char directory[1024];
    (void)term_working_directory_copy(terminal, directory, sizeof(directory));
    CHECK(strcmp(directory, "/home/user/my project") == 0);
    write_text(terminal, "\x1b]7;file://hostile.example/etc/passwd\x07");
    (void)term_working_directory_copy(terminal, directory, sizeof(directory));
    CHECK(strcmp(directory, "/home/user/my project") == 0);
    term_free(terminal);
}

static void test_color_scheme_reports(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    write_text(terminal, "\x1b[?996n");
    uint8_t output[256];
    size_t length = term_take_output(terminal, output, sizeof(output));
    CHECK(length == 9 && memcmp(output, "\x1b[?997;1n", 9) == 0);
    write_text(terminal, "\x1b[?2031h");
    CHECK((term_modes(terminal) & TERM_MODE_COLOR_SCHEME_NOTIFICATIONS) != 0);
    CHECK(term_take_output(terminal, output, sizeof(output)) == 0);
    term_set_color_scheme_dark(terminal, false);
    length = term_take_output(terminal, output, sizeof(output));
    CHECK(length == 9 && memcmp(output, "\x1b[?997;2n", 9) == 0);
    write_text(terminal, "\x1b[?2031l");
    term_set_color_scheme_dark(terminal, true);
    CHECK(term_take_output(terminal, output, sizeof(output)) == 0);
    term_free(terminal);
}

static void test_command_output_range(void)
{
    TermTerminal *terminal = make_terminal(20, 5);
    uint32_t start = 0;
    uint32_t end = 0;
    CHECK(!term_last_command_output_range(terminal, &start, &end));
    write_text(terminal, "\x1b]133;A\x07" "cmd\n" "\x1b]133;C\x07" "out\n" "\x1b]133;D;0\x07");
    CHECK(term_last_command_output_range(terminal, &start, &end));
    CHECK(start == 1 && end == 2);
    uint8_t copy[64];
    size_t length = term_logical_copy_text(terminal, start, 0, end, 19, copy, sizeof(copy));
    CHECK(length >= 4 && strstr((const char *)copy, "out") != NULL);
    term_free(terminal);

    TermConfig config = {
        .columns = 20, .rows = 2, .max_columns = 40, .max_rows = 10, .scrollback_lines = 3,
    };
    TermError error = TERM_ERROR_NONE;
    terminal = term_new(&config, &error);
    CHECK(terminal != NULL);
    write_text(terminal, "\x1b]133;A\x07" "cmd\n" "\x1b]133;C\x07" "out\n" "\x1b]133;D;0\x07");
    write_text(terminal, "one\ntwo\nthree\nfour\nfive\nsix\nseven\n");
    CHECK(!term_last_command_output_range(terminal, &start, &end));
    term_free(terminal);
}

static void test_kitty_keyboard_control(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    CHECK(term_kitty_keyboard_flags(terminal) == 0);
    write_text(terminal, "\x1b[>1u");
    CHECK(term_kitty_keyboard_flags(terminal) == 1);
    write_text(terminal, "\x1b[>3u");
    CHECK(term_kitty_keyboard_flags(terminal) == 3);
    write_text(terminal, "\x1b[<u");
    CHECK(term_kitty_keyboard_flags(terminal) == 1);
    write_text(terminal, "\x1b[=3;2u");
    CHECK(term_kitty_keyboard_flags(terminal) == 3);
    write_text(terminal, "\x1b[=1;3u");
    CHECK(term_kitty_keyboard_flags(terminal) == 2);
    write_text(terminal, "\x1b[?u");
    uint8_t output[64];
    size_t length = term_take_output(terminal, output, sizeof(output));
    CHECK(length == 5 && memcmp(output, "\x1b[?2u", 5) == 0);
    write_text(terminal, "\x1b[?1049h\x1b[>7u");
    CHECK(term_kitty_keyboard_flags(terminal) == 7);
    write_text(terminal, "\x1b[?1049l");
    CHECK(term_kitty_keyboard_flags(terminal) == 2);
    term_free(terminal);
}

static void test_palette_color_stack(void)
{
    TermTerminal *terminal = make_terminal(10, 3);
    write_text(terminal, "\x1b]4;1;rgb:00/ff/ff\x07\x1b[#P");
    write_text(terminal, "\x1b]4;1;rgb:ff/00/00\x07");
    uint8_t palette[256][3];
    term_copy_palette(terminal, palette);
    CHECK(palette[1][0] == 0xff && palette[1][1] == 0 && palette[1][2] == 0);
    write_text(terminal, "\x1b[#Q");
    term_copy_palette(terminal, palette);
    CHECK(palette[1][0] == 0 && palette[1][1] == 0xff && palette[1][2] == 0xff);
    write_text(terminal, "\x1b[#R");
    uint8_t output[64];
    size_t length = term_take_output(terminal, output, sizeof(output));
    const char expected[] = "\x1b[?0;1#Q";
    CHECK(length == sizeof(expected) - 1);
    CHECK(memcmp(output, expected, length) == 0);
    term_free(terminal);
}


static void test_theme_seed_never_clobbers_application_palette(void)
{
    /* the iso architecture seeds the theme over a control channel that
       races shell output — an application that sets palette entries before
       the seed lands must keep its colors regardless of arrival order */
    TermTerminal *terminal = make_terminal(10, 3);
    write_text(terminal, "\x1b]4;1;rgb:00/ff/ff\x07");
    uint8_t foreground[3] = {200, 200, 200};
    uint8_t background[3] = {10, 10, 10};
    uint8_t theme[16][3] = {{0}};
    theme[1][0] = 207; theme[1][1] = 123; theme[1][2] = 130;
    theme[2][0] = 1; theme[2][1] = 2; theme[2][2] = 3;
    term_set_initial_colors(terminal, foreground, background, (const uint8_t (*)[3])theme);
    uint8_t palette[256][3];
    term_copy_palette(terminal, palette);
    CHECK(palette[1][0] == 0 && palette[1][1] == 0xff && palette[1][2] == 0xff);
    CHECK(palette[2][0] == 1 && palette[2][1] == 2 && palette[2][2] == 3);
    /* resetting the entry re-enables seeding for it */
    write_text(terminal, "\x1b]104;1\x07");
    theme[1][0] = 9; theme[1][1] = 9; theme[1][2] = 9;
    term_set_initial_colors(terminal, foreground, background, (const uint8_t (*)[3])theme);
    term_copy_palette(terminal, palette);
    CHECK(palette[1][0] == 9 && palette[1][1] == 9 && palette[1][2] == 9);
    term_free(terminal);
}


static void test_seeding_is_idempotent_and_resize_stable(void)
{
    /* critical-system idempotency: control operations must be safe under
       duplication — reapplying the same seed or resize is a no-op on
       observable state */
    TermTerminal *terminal = make_terminal(10, 3);
    uint8_t foreground[3] = {200, 200, 200};
    uint8_t background[3] = {10, 10, 10};
    uint8_t theme[16][3] = {{0}};
    theme[1][0] = 207; theme[1][1] = 123; theme[1][2] = 130;
    write_text(terminal, "\x1b]4;1;rgb:00/ff/ff\x07");
    for (unsigned round = 0; round < 3; round++) {
        term_set_initial_colors(terminal, foreground, background, (const uint8_t (*)[3])theme);
    }
    uint8_t palette[256][3];
    term_copy_palette(terminal, palette);
    CHECK(palette[1][0] == 0 && palette[1][1] == 0xff && palette[1][2] == 0xff);
    /* same-size resize repeatedly: content must be byte-identical */
    write_text(terminal, "AB");
    term_resize(terminal, 10, 3);
    term_resize(terminal, 10, 3);
    const TermCell *cell = term_cell_at(terminal, 0, 0);
    CHECK(cell != NULL && cell->scalar == (TermScalar)'A');
    cell = term_cell_at(terminal, 0, 1);
    CHECK(cell != NULL && cell->scalar == (TermScalar)'B');
    term_free(terminal);
}

static void test_rectangle_sgr_report(void)
{
    TermTerminal *terminal = make_terminal(10, 3);
    write_text(terminal, "\x1b[1;31mAB\x1b[1;1;1;2#|");
    uint8_t output[128];
    size_t length = term_take_output(terminal, output, sizeof(output));
    const char expected[] = "\x1b[0;1;31m";
    CHECK(length == sizeof(expected) - 1);
    CHECK(memcmp(output, expected, length) == 0);

    write_text(terminal, "\x1b[0;31m\x1b[1;2HC\x1b[1;1;1;2#|");
    length = term_take_output(terminal, output, sizeof(output));
    const char color_only[] = "\x1b[0;31m";
    CHECK(length == sizeof(color_only) - 1);
    CHECK(memcmp(output, color_only, length) == 0);
    term_free(terminal);
}

static void test_decscpp_column_selection(void)
{
    TermTerminal *terminal = make_terminal(80, 3);
    write_text(terminal, "\x1b[132$|");
    CHECK(term_columns(terminal) == 132);
    CHECK((term_modes(terminal) & TERM_MODE_132_COLUMNS) != 0);
    write_text(terminal, "\x1b[1;90H");
    CHECK(term_cursor(terminal).column == 89);
    write_text(terminal, "\x1b[80$|");
    CHECK(term_columns(terminal) == 80);
    CHECK((term_modes(terminal) & TERM_MODE_132_COLUMNS) == 0);
    CHECK(term_cursor(terminal).column == 79);
    write_text(terminal, "\x1b[0$|");
    CHECK(term_columns(terminal) == 80);
    term_free(terminal);
}

static void test_rectangle_checksum_report(void)
{
    TermTerminal *terminal = make_terminal(10, 3);
    write_text(terminal, "AB\x1b[7;0;1;1;1;2*y");
    uint8_t output[128];
    size_t length = term_take_output(terminal, output, sizeof(output));
    const char expected[] = "\x1bP7!~FF7D\x1b\\";
    CHECK(length == sizeof(expected) - 1);
    CHECK(memcmp(output, expected, length) == 0);

    write_text(terminal, "\x1b[1#y\x1b[8;0;1;1;1;2*y");
    length = term_take_output(terminal, output, sizeof(output));
    const char positive[] = "\x1bP8!~0083\x1b\\";
    CHECK(length == sizeof(positive) - 1);
    CHECK(memcmp(output, positive, length) == 0);
    term_free(terminal);
}

static void test_tab_stop_report(void)
{
    TermTerminal *terminal = make_terminal(10, 3);
    write_text(terminal, "\x1b[3g\x1b[3G\x1bH\x1b[5G\x1bH\x1b[2$w");
    uint8_t output[128];
    size_t length = term_take_output(terminal, output, sizeof(output));
    const char expected[] = "\x1bP2$u3/5\x1b\\";
    CHECK(length == sizeof(expected) - 1);
    CHECK(memcmp(output, expected, length) == 0);
    term_free(terminal);
}

static void test_displayed_extent_and_terminal_parameter_reports(void)
{
    TermTerminal *terminal = make_terminal(10, 4);
    write_text(terminal, "\x1b[\"v\x1b[0x");
    uint8_t output[128];
    size_t length = term_take_output(terminal, output, sizeof(output));
    const char expected[] = "\x1b[4;10;0;0;0\"w\x1b[2;1;1;1;1;1;0x";
    CHECK(length == sizeof(expected) - 1);
    CHECK(memcmp(output, expected, length) == 0);
    term_free(terminal);
}

static void test_readonly_unicode_width_modes(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    write_text(terminal, "\x1b[?1020$p\x1b[?1021$p\x1b[?1022$p\x1b[?1023$p");
    uint8_t output[160];
    size_t length = term_take_output(terminal, output, sizeof(output));
    const char expected[] = "\x1b[?1020;1$y\x1b[?1021;2$y\x1b[?1022;1$y\x1b[?1023;1$y";
    CHECK(length == sizeof(expected) - 1);
    CHECK(memcmp(output, expected, length) == 0);
    write_text(terminal, "\x1b[?1020l\x1b[?1022l\x1b[?1020$p\x1b[?1022$p");
    length = term_take_output(terminal, output, sizeof(output));
    CHECK(length == sizeof("\x1b[?1020;1$y\x1b[?1022;1$y") - 1);
    term_free(terminal);
}

static void test_xtmargins_options(void)
{
    TermTerminal *terminal = make_terminal(10, 4);
    write_text(terminal, "\x1b[?69h\x1b[3;6s");
    write_text(terminal, "\x1b[1;4H\r");
    CHECK(term_cursor(terminal).column == 2);
    write_text(terminal, "\x1b[?e");
    uint8_t output[64];
    size_t length = term_take_output(terminal, output, sizeof(output));
    CHECK(length == sizeof("\x1b[>0;7e") - 1);
    CHECK(memcmp(output, "\x1b[>0;7e", length) == 0);

    write_text(terminal, "\x1b[1;8H\r");
    CHECK(term_cursor(terminal).column == 0);
    write_text(terminal, "\x1b[>0e\x1b[>1;4e\x1b[1;8H\r");
    CHECK(term_cursor(terminal).column == 2);
    write_text(terminal, "\x1b[>0e\x1b[>1e\x1b[2;3r\x1b[1;4H\r");
    CHECK(term_cursor(terminal).column == 0);
    write_text(terminal, "\x1b[>e\x1b[1;4H\r");
    CHECK(term_cursor(terminal).column == 2);
    term_free(terminal);
}

static void test_select_to_clipboard_mode(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    write_text(terminal, "\x1b[?1041h");
    CHECK((term_modes(terminal) & TERM_MODE_SELECT_TO_CLIPBOARD) != 0);
    write_text(terminal, "\x1b[?1041$p");
    uint8_t output[64];
    size_t length = term_take_output(terminal, output, sizeof(output));
    CHECK(length == sizeof("\x1b[?1041;1$y") - 1);
    CHECK(memcmp(output, "\x1b[?1041;1$y", length) == 0);
    write_text(terminal, "\x1b[?1041l");
    CHECK((term_modes(terminal) & TERM_MODE_SELECT_TO_CLIPBOARD) == 0);
    term_free(terminal);
}

static void test_bell_window_modes(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    write_text(terminal, "\x1b[?1042h\x1b[?1043h");
    CHECK((term_modes(terminal) & TERM_MODE_BELL_URGENT) != 0);
    CHECK((term_modes(terminal) & TERM_MODE_BELL_RAISES_WINDOW) != 0);
    write_text(terminal, "\x1b[?1042$p\x1b[?1043$p");
    uint8_t output[96];
    size_t length = term_take_output(terminal, output, sizeof(output));
    CHECK(length == sizeof("\x1b[?1042;1$y\x1b[?1043;1$y") - 1);
    CHECK(memcmp(output, "\x1b[?1042;1$y\x1b[?1043;1$y", length) == 0);
    write_text(terminal, "\x1b[?1042l\x1b[?1043l");
    CHECK((term_modes(terminal) & (TERM_MODE_BELL_URGENT | TERM_MODE_BELL_RAISES_WINDOW)) == 0);
    term_free(terminal);
}

static void test_delete_key_mode1037(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    CHECK((term_modes(terminal) & TERM_MODE_DELETE_SENDS_DEL) == 0);
    write_text(terminal, "\x1b[?1037h");
    CHECK((term_modes(terminal) & TERM_MODE_DELETE_SENDS_DEL) != 0);
    write_text(terminal, "\x1b[?1037$p");
    uint8_t output[64];
    size_t length = term_take_output(terminal, output, sizeof(output));
    CHECK(length == sizeof("\x1b[?1037;1$y") - 1);
    CHECK(memcmp(output, "\x1b[?1037;1$y", length) == 0);

    TermSpecialKeyOptions options = {
        .modify_cursor_keys = 2,
        .modify_function_keys = 2,
        .delete_sends_del = true,
    };
    uint8_t encoded[8];
    length = term_encode_key_options(TERM_KEY_DELETE, 0, false, &options, encoded, sizeof(encoded));
    CHECK(length == 1);
    CHECK(encoded[0] == 0x7f);
    term_free(terminal);
}

static void test_keyboard_action_and_newline_modes(void)
{
    TermTerminal *terminal = make_terminal(8, 3);
    write_text(terminal, "\x1b[2h");
    CHECK((term_modes(terminal) & TERM_MODE_KEYBOARD_LOCKED) != 0);
    write_text(terminal, "\x1b[2l");
    CHECK((term_modes(terminal) & TERM_MODE_KEYBOARD_LOCKED) == 0);
    write_text(terminal, "abc\x1b[20h\nX");
    CHECK(term_cursor(terminal).column == 1);
    const TermCell *cell = term_view_cell_at(terminal, 1, 0, 0);
    CHECK(cell != NULL && cell->scalar == 'X');
    write_text(terminal, "\x1b[20l\x1b[2;4H\nY");
    CHECK(term_cursor(terminal).column == 4);
    term_free(terminal);

    TermSpecialKeyOptions options = {
        .modify_cursor_keys = 2,
        .modify_function_keys = 2,
        .automatic_newline = true,
    };
    uint8_t encoded[8];
    size_t length = term_encode_key_options(TERM_KEY_ENTER, 0, false, &options, encoded, sizeof(encoded));
    CHECK(length == 2);
    CHECK(encoded[0] == '\r' && encoded[1] == '\n');
}

static void test_mode67_controls_backarrow_key(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    CHECK((term_modes(terminal) & TERM_MODE_BACKARROW_SENDS_BACKSPACE) == 0);
    write_text(terminal, "\x1b[?67h");
    CHECK((term_modes(terminal) & TERM_MODE_BACKARROW_SENDS_BACKSPACE) != 0);
    write_text(terminal, "\x1b[?67$p");
    uint8_t output[64];
    size_t length = term_take_output(terminal, output, sizeof(output));
    CHECK(length == sizeof("\x1b[?67;1$y") - 1);
    CHECK(memcmp(output, "\x1b[?67;1$y", length) == 0);
    write_text(terminal, "\x1b[?67l");
    CHECK((term_modes(terminal) & TERM_MODE_BACKARROW_SENDS_BACKSPACE) == 0);
    term_free(terminal);
}

static void test_low_mode_reset_preserves_high_mode_bits(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    write_text(terminal, "\x1b[?1037h\x1b=");
    CHECK((term_modes(terminal) & TERM_MODE_APPLICATION_KEYPAD) != 0);
    CHECK((term_modes(terminal) & TERM_MODE_DELETE_SENDS_DEL) != 0);
    write_text(terminal, "\x1b>");
    CHECK((term_modes(terminal) & TERM_MODE_APPLICATION_KEYPAD) == 0);
    CHECK((term_modes(terminal) & TERM_MODE_DELETE_SENDS_DEL) != 0);
    write_text(terminal, "\x1b[?3h\x1b[?3l");
    CHECK((term_modes(terminal) & TERM_MODE_DELETE_SENDS_DEL) != 0);
    term_free(terminal);
}

static void test_mode66_controls_application_keypad(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    CHECK((term_modes(terminal) & TERM_MODE_APPLICATION_KEYPAD) == 0);
    write_text(terminal, "\x1b[?66h");
    CHECK((term_modes(terminal) & TERM_MODE_APPLICATION_KEYPAD) != 0);
    write_text(terminal, "\x1b[?66$p");
    uint8_t output[64];
    size_t length = term_take_output(terminal, output, sizeof(output));
    CHECK(length == sizeof("\x1b[?66;1$y") - 1);
    CHECK(memcmp(output, "\x1b[?66;1$y", length) == 0);
    write_text(terminal, "\x1b[?66l");
    CHECK((term_modes(terminal) & TERM_MODE_APPLICATION_KEYPAD) == 0);
    term_free(terminal);
}

static void test_mode1046_gates_alternate_screen_switching(void)
{
    TermTerminal *terminal = make_terminal(10, 3);
    write_text(terminal, "\x1b[?1049h");
    CHECK(term_screen(terminal) == TERM_SCREEN_ALTERNATE);
    write_text(terminal, "\x1b[?1046l");
    CHECK(term_screen(terminal) == TERM_SCREEN_NORMAL);
    write_text(terminal, "\x1b[?1049h");
    CHECK(term_screen(terminal) == TERM_SCREEN_NORMAL);
    write_text(terminal, "\x1b[?1046h\x1b[?1046$p");
    uint8_t output[64];
    size_t length = term_take_output(terminal, output, sizeof(output));
    CHECK(length == sizeof("\x1b[?1046;1$y") - 1);
    CHECK(memcmp(output, "\x1b[?1046;1$y", length) == 0);
    write_text(terminal, "\x1b[?1049h");
    CHECK(term_screen(terminal) == TERM_SCREEN_ALTERNATE);
    term_free(terminal);
}

static void test_synchronized_output_mode_state_and_completion_event(void)
{
    TermTerminal *terminal = make_terminal(10, 3);
    write_text(terminal, "\x1b[?2026h");
    CHECK(term_synchronized_output(terminal));
    (void)term_take_events(terminal);
    write_text(terminal, "\x1b[?2026l");
    CHECK(!term_synchronized_output(terminal));
    CHECK((term_take_events(terminal) & TERM_EVENT_SCREEN_CHANGED) != 0);
    write_text(terminal, "\x1b[?2026h\x1b[?2026$p");
    uint8_t output[64];
    size_t length = term_take_output(terminal, output, sizeof(output));
    CHECK(memcmp(output, "\x1b[?2026;1$y", length) == 0);
    term_free(terminal);
}

static void test_resize_growth_before_first_alternate_screen_entry(void)
{
    /* the alternate screen cell buffer is lazily allocated, but its
       order/wrapped arrays exist from term_new — growth with the buffer
       still unallocated must grow those arrays too, or the first 1049h
       after enlarging the window writes out of bounds (the btop crash) */
    TermTerminal *terminal = make_terminal(10, 4);
    CHECK(term_resize(terminal, 120, 40));
    write_text(terminal, "\x1b[?1049h");
    CHECK(term_validate_invariants(terminal));
    write_text(terminal, "alternate-screen-write-after-growth");
    CHECK(term_validate_invariants(terminal));
    char text[1024];
    collect_visible_terminal_text(terminal, text, sizeof(text));
    CHECK(strstr(text, "alternate-screen-write-after-growth") != NULL);
    /* and the reverse order: allocated first, then grown while inactive */
    write_text(terminal, "\x1b[?1049l");
    CHECK(term_resize(terminal, 150, 70));
    write_text(terminal, "\x1b[?1049h");
    CHECK(term_validate_invariants(terminal));
    write_text(terminal, "second-entry");
    collect_visible_terminal_text(terminal, text, sizeof(text));
    CHECK(strstr(text, "second-entry") != NULL);
    write_text(terminal, "\x1b[?1049l");
    term_free(terminal);
}

static void test_resize_shared_unicode_history(void)
{
    TermTerminal *t = make_terminal(24, 5);
    for (unsigned i = 0; i < 140; i++) write_text(t, "a\xcc\x81東京한글\r\n");
    CHECK(term_scrollback_count(t) == 100);
    write_text(t, "\x1b[?1049h\x1b]8;;https://example.org\x1b\\🙂e\xcc\x81\x1b]8;;\x1b\\");
    for (unsigned i = 0; i < 6; i++) {
        (void)term_take_events(t);
        CHECK(term_resize(t, 150, 64) && term_validate_invariants(t));
        CHECK((term_take_events(t) & TERM_EVENT_SCROLLBACK_CHANGED) != 0);
        CHECK(term_resize(t, 16, 5) && term_validate_invariants(t));
        CHECK(t->max_columns == 16 && t->max_rows == 5);
        uint8_t text[64];
        const char *expected = "a\xcc\x81東京한글";
        size_t n = term_line_copy_text(t, 0, text, sizeof(text));
        CHECK(n == strlen(expected) && memcmp(text, expected, n) == 0);
    }
    write_text(t, "\x1b[?1049l\x1b[3J\x1b[2J");
    CHECK(term_validate_invariants(t));
    term_free(t);
}

static void test_repeated_horizontal_reflow_preserves_text_order(void)
{
    TermTerminal *terminal = make_terminal(10, 4);
    write_text(terminal, "abc\r\nabcdefghijkl\r\nxy");
    static const uint16_t widths[] = {5, 20, 7, 10};
    for (unsigned i = 0; i < sizeof(widths) / sizeof(widths[0]); i++) {
        CHECK(term_resize(terminal, widths[i], 4));
        CHECK(term_validate_invariants(terminal));
        char text[1024];
        collect_visible_terminal_text(terminal, text, sizeof(text));
        CHECK(strcmp(text, "abcabcdefghijklxy") == 0);
    }
    term_free(terminal);
}

static void test_deccolm_requires_permission_and_reports_size_change(void)
{
    TermTerminal *terminal = make_terminal(100, 4);
    write_text(terminal, "x");
    write_text(terminal, "\x1b[?3h");
    CHECK(term_columns(terminal) == 100);
    write_text(terminal, "\x1b[?40h\x1b[?3h");
    CHECK(term_columns(terminal) == 132);
    CHECK((term_take_events(terminal) & TERM_EVENT_SIZE_CHANGED) != 0);
    CHECK(term_cell_at(terminal, 0, 0)->scalar == ' ');
    write_text(terminal, "\x1b[?3l");
    CHECK(term_columns(terminal) == 80);
    CHECK((term_modes(terminal) & TERM_MODE_132_COLUMNS) == 0);
    write_text(terminal, "\x1b[?3$p");
    uint8_t output[64];
    size_t length = term_take_output(terminal, output, sizeof(output));
    CHECK(memcmp(output, "\x1b[?3;2$y", length) == 0);
    write_text(terminal, "\x1b[?5h\x1b[?5$p");
    length = term_take_output(terminal, output, sizeof(output));
    CHECK(memcmp(output, "\x1b[?5;1$y", length) == 0);
    write_text(terminal, "\x1b[?1007;1010;1011h\x1b[?1007$p\x1b[?1010$p\x1b[?1011$p");
    length = term_take_output(terminal, output, sizeof(output));
    const char scroll_modes[] = "\x1b[?1007;1$y\x1b[?1010;1$y\x1b[?1011;1$y";
    CHECK(length == strlen(scroll_modes));
    CHECK(memcmp(output, scroll_modes, length) == 0);
    term_free(terminal);
}

static void test_deccolm_no_clear_mode_preserves_content(void)
{
    TermTerminal *terminal = make_terminal(80, 4);
    write_text(terminal, "keep");
    write_text(terminal, "\x1b[?40h\x1b[?95h\x1b[?3h");
    CHECK(term_columns(terminal) == 132);
    bool found = false;
    for (uint16_t row = 0; row < term_rows(terminal); row++) {
        if (term_cell_at(terminal, row, 0)->scalar == 'k' &&
            term_cell_at(terminal, row, 3)->scalar == 'p') found = true;
    }
    CHECK(found);
    term_free(terminal);
}

static void test_dynamic_colors_set_query_and_reset(void)
{
    TermTerminal *terminal = make_terminal(10, 3);
    uint8_t palette[256][3];
    uint8_t rgb[3];
    write_text(terminal, "\x1b]4;1;#ff0011\x07");
    CHECK((term_take_events(terminal) & TERM_EVENT_COLOR_CHANGED) != 0);
    term_copy_palette(terminal, (uint8_t (*)[3])palette);
    CHECK(palette[1][0] == 0xff && palette[1][1] == 0x00 && palette[1][2] == 0x11);
    write_text(terminal, "\x1b]4;1;?\x07");
    uint8_t output[128];
    size_t length = term_take_output(terminal, output, sizeof(output));
    const char palette_query[] = "\x1b]4;1;rgb:ff/00/11\x07";
    CHECK(length == strlen(palette_query));
    CHECK(memcmp(output, palette_query, length) == 0);
    write_text(terminal, "\x1b]10;rgb:00/ff/00\x07");
    term_default_color_rgb(terminal, true, rgb);
    CHECK(rgb[0] == 0 && rgb[1] == 0xff && rgb[2] == 0);
    write_text(terminal, "\x1b]10;?\x07");
    length = term_take_output(terminal, output, sizeof(output));
    const char foreground_query[] = "\x1b]10;rgb:00/ff/00\x07";
    CHECK(length == strlen(foreground_query));
    CHECK(memcmp(output, foreground_query, length) == 0);
    write_text(terminal, "\x1b]10;?\x1b\\");
    length = term_take_output(terminal, output, sizeof(output));
    const char foreground_query_st[] = "\x1b]10;rgb:00/ff/00\x1b\\";
    CHECK(length == strlen(foreground_query_st));
    CHECK(memcmp(output, foreground_query_st, length) == 0);
    write_text(terminal, "\x1b]12;#123456\x07");
    term_cursor_color_rgb(terminal, rgb);
    CHECK(rgb[0] == 0x12 && rgb[1] == 0x34 && rgb[2] == 0x56);
    write_text(terminal, "\x1b]12;?\x07");
    length = term_take_output(terminal, output, sizeof(output));
    const char cursor_query[] = "\x1b]12;rgb:12/34/56\x07";
    CHECK(length == strlen(cursor_query));
    CHECK(memcmp(output, cursor_query, length) == 0);
    write_text(terminal, "\x1b]112;\x07");
    term_cursor_color_rgb(terminal, rgb);
    CHECK(rgb[0] == 0xdd && rgb[1] == 0xdd && rgb[2] == 0xdd);
    write_text(terminal, "\x1b]110;\x07\x1b]104;1\x07");
    term_default_color_rgb(terminal, true, rgb);
    CHECK(rgb[0] == 0xdd && rgb[1] == 0xdd && rgb[2] == 0xdd);
    term_copy_palette(terminal, (uint8_t (*)[3])palette);
    CHECK(palette[1][0] == 0xcc && palette[1][1] == 0 && palette[1][2] == 0);
    write_text(terminal, "\x1b]4;1;not-a-color\x07");
    term_copy_palette(terminal, (uint8_t (*)[3])palette);
    CHECK(palette[1][0] == 0xcc && palette[1][1] == 0 && palette[1][2] == 0);
    term_free(terminal);
}

static void test_window_size_and_title_reports_and_title_stack(void)
{
    TermTerminal *terminal = make_terminal(24, 7);
    write_text(terminal, "\x1b]2;first\x07");
    write_text(terminal, "\x1b[18t");
    uint8_t output[512];
    size_t length = term_take_output(terminal, output, sizeof(output));
    CHECK(memcmp(output, "\x1b[8;7;24t", length) == 0);
    write_text(terminal, "\x1b[21t");
    length = term_take_output(terminal, output, sizeof(output));
    CHECK(memcmp(output, "\x1b]lfirst\x1b\\", length) == 0);
    write_text(terminal, "\x1b[22;2t");
    write_text(terminal, "\x1b]2;second\x07");
    write_text(terminal, "\x1b[23;2t");
    CHECK(strcmp(term_title(terminal), "first") == 0);
    write_text(terminal, "\x1b[22;2;4t");
    write_text(terminal, "\x1b]2;third\x07");
    write_text(terminal, "\x1b[23;2;4t");
    CHECK(strcmp(term_title(terminal), "first") == 0);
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

static void test_vertical_resize_preserves_bottom_and_restores_scrollback(void)
{
    TermTerminal *terminal = make_terminal(8, 3);
    write_text(terminal, "a\r\nb\r\nc");
    CHECK(term_scrollback_count(terminal) == 0);
    CHECK(term_resize(terminal, 8, 2));
    CHECK(term_validate_invariants(terminal));
    CHECK(term_scrollback_count(terminal) == 1);
    CHECK(term_scrollback_cell_at(terminal, 0, 0)->scalar == 'a');
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 'b');
    CHECK(term_cell_at(terminal, 1, 0)->scalar == 'c');
    CHECK(term_resize(terminal, 8, 3));
    CHECK(term_validate_invariants(terminal));
    CHECK(term_scrollback_count(terminal) == 0);
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 'a');
    CHECK(term_cell_at(terminal, 1, 0)->scalar == 'b');
    CHECK(term_cell_at(terminal, 2, 0)->scalar == 'c');
    term_free(terminal);
}

static void test_horizontal_resize_reflows_wrapped_lines(void)
{
    TermTerminal *terminal = make_terminal(10, 4);
    write_text(terminal, "abcdefghijklmno");
    CHECK(term_cell_at(terminal, 1, 4)->scalar == 'o');
    CHECK(term_resize(terminal, 20, 4));
    CHECK(term_validate_invariants(terminal));
    for (uint16_t column = 0; column < 15; column++) {
        CHECK(term_cell_at(terminal, 0, column)->scalar == (uint32_t)('a' + column));
    }
    CHECK(term_cell_at(terminal, 1, 0)->scalar == ' ');
    CHECK(term_cursor(terminal).row == 0);
    CHECK(term_cursor(terminal).column == 15);
    CHECK(term_resize(terminal, 8, 4));
    CHECK(term_validate_invariants(terminal));
    CHECK(term_cell_at(terminal, 0, 7)->scalar == 'h');
    CHECK(term_cell_at(terminal, 1, 0)->scalar == 'i');
    CHECK(term_cell_at(terminal, 1, 6)->scalar == 'o');
    term_free(terminal);
}

static void test_horizontal_resize_reflows_scrollback(void)
{
    TermTerminal *terminal = make_terminal(10, 3);
    write_text(terminal, "abcdefghijklmno\r\nx\r\ny\r\nz");
    CHECK(term_scrollback_count(terminal) > 0);
    CHECK(term_resize(terminal, 20, 3));
    CHECK(term_validate_invariants(terminal));
    bool found_reflowed = false;
    for (uint16_t line = 0; line < term_scrollback_count(terminal); line++) {
        if (term_scrollback_cell_at(terminal, line, 0)->scalar == 'a' &&
            term_scrollback_cell_at(terminal, line, 14)->scalar == 'o') {
            found_reflowed = true;
        }
    }
    for (uint16_t row = 0; row < 3 && !found_reflowed; row++) {
        if (term_cell_at(terminal, row, 0)->scalar == 'a' &&
            term_cell_at(terminal, row, 14)->scalar == 'o') {
            found_reflowed = true;
        }
    }
    CHECK(found_reflowed);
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

static void test_true_color_semicolon_and_colon(void)
{
    TermTerminal *terminal = make_terminal(10, 2);
    write_text(terminal, "\x1b[38;2;10;20;30mA");
    const TermCell *a = term_cell_at(terminal, 0, 0);
    TermColor a_color = term_color_unpack(a->foreground);
    CHECK(a_color.kind == TERM_COLOR_RGB);
    CHECK(a_color.r == 10 && a_color.g == 20 && a_color.b == 30);
    write_text(terminal, "\x1b[38:2:40:50:60mB");
    const TermCell *b = term_cell_at(terminal, 0, 1);
    TermColor b_color = term_color_unpack(b->foreground);
    CHECK(b_color.kind == TERM_COLOR_RGB);
    CHECK(b_color.r == 40 && b_color.g == 50 && b_color.b == 60);
    write_text(terminal, "\x1b[48:5:196mC");
    TermColor c_background = term_color_unpack(term_cell_at(terminal, 0, 2)->background);
    CHECK(c_background.kind == TERM_COLOR_INDEXED);
    CHECK(c_background.index == 196);
    term_free(terminal);
}

static void test_strings_and_charset_sequences_are_consumed(void)
{
    TermTerminal *terminal = make_terminal(10, 2);
    write_text(terminal, "\x1b]0;title\x07x");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 'x');
    write_text(terminal, "\x1b[2J\x1b[H\x1b(By");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 'y');
    write_text(terminal, "\x1b[2J\x1b[H\x1bPignored\x1b\\z");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 'z');
    term_free(terminal);
}

static void test_malformed_csi_is_ignored_without_losing_following_input(void)
{
    TermTerminal *terminal = make_terminal(10, 2);
    write_text(terminal, "\x1b[1?2Hok");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 'o');
    CHECK(term_cell_at(terminal, 0, 1)->scalar == 'k');
    term_free(terminal);
}

static void test_empty_csi_parameters_and_decaln(void)
{
    TermTerminal *terminal = make_terminal(5, 2);
    write_text(terminal, "\x1b[;3Hx");
    CHECK(term_cursor(terminal).row == 0);
    CHECK(term_cursor(terminal).column == 3);
    CHECK(term_cell_at(terminal, 0, 2)->scalar == 'x');
    write_text(terminal, "\x1b#8");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 'E');
    CHECK(term_cell_at(terminal, 1, 4)->scalar == 'E');
    CHECK(term_cursor(terminal).row == 0);
    CHECK(term_cursor(terminal).column == 0);
    term_free(terminal);
}

static void test_insert_mode_shifts_existing_cells(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    write_text(terminal, "abc\x1b[1;1H\x1b[4hZ\x1b[4l");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 'Z');
    CHECK(term_cell_at(terminal, 0, 1)->scalar == 'a');
    CHECK(term_cell_at(terminal, 0, 2)->scalar == 'b');
    CHECK(term_validate_invariants(terminal));
    term_free(terminal);
}

static void test_scrolled_view_maps_scrollback_then_screen(void)
{
    TermTerminal *terminal = make_terminal(8, 3);
    write_text(terminal, "a\r\nb\r\nc\r\nd\r\ne");
    CHECK(term_view_cell_at(terminal, 0, 0, 0)->scalar == 'c');
    CHECK(term_view_cell_at(terminal, 0, 0, 1)->scalar == 'b');
    CHECK(term_view_cell_at(terminal, 1, 0, 1)->scalar == 'c');
    CHECK(term_view_cell_at(terminal, 0, 0, 2)->scalar == 'a');
    CHECK(term_view_cell_at(terminal, 0, 0, 3) == NULL);
    term_free(terminal);
}

static void test_dec_graphics_charset_maps_line_drawing(void)
{
    TermTerminal *terminal = make_terminal(10, 2);
    write_text(terminal, "\x1b(0lqk\x1b(Bx");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 0x250c);
    CHECK(term_cell_at(terminal, 0, 1)->scalar == 0x2500);
    CHECK(term_cell_at(terminal, 0, 2)->scalar == 0x2510);
    CHECK(term_cell_at(terminal, 0, 3)->scalar == 'x');
    term_free(terminal);
}

static void test_copy_text_from_view_selection(void)
{
    TermTerminal *terminal = make_terminal(8, 3);
    write_text(terminal, "ab\r\ncd");
    uint8_t text[32];
    size_t required = term_view_copy_text(terminal, 0, 0, 1, 1, 1, text, sizeof(text));
    CHECK(required == 4);
    CHECK(memcmp(text, "b\ncd", 4) == 0);
    term_free(terminal);
}

static void test_copy_text_includes_scrolled_rows_and_wide_scalars(void)
{
    TermTerminal *terminal = make_terminal(8, 3);
    write_text(terminal, "aa\r\nbb\r\ncc\r\ndd\r\n\xe6\x97\xa5x");
    uint8_t text[32];
    size_t required = term_view_copy_text(terminal, 1, 0, 0, 1, 1, text, sizeof(text));
    CHECK(required == 5);
    CHECK(memcmp(text, "bb\ncc", 5) == 0);
    required = term_view_copy_text(terminal, 0, 2, 0, 2, 2, text, sizeof(text));
    CHECK(required == 4);
    CHECK(memcmp(text, "\xe6\x97\xa5x", 4) == 0);
    term_free(terminal);
}

static void test_origin_mode_addresses_cursor_within_scroll_region(void)
{
    TermTerminal *terminal = make_terminal(10, 6);
    write_text(terminal, "\x1b[2;5r\x1b[?6h\x1b[1;1Hx");
    CHECK(term_cell_at(terminal, 1, 0)->scalar == 'x');
    write_text(terminal, "\x1b[99Bx");
    CHECK(term_cursor(terminal).row == 4);
    write_text(terminal, "\x1b[?6l\x1b[1;1H");
    CHECK(term_cursor(terminal).row == 0);
    term_free(terminal);
}

static void test_cursor_vertical_movement_ignores_scroll_region_without_origin_mode(void)
{
    TermTerminal *terminal = make_terminal(10, 6);
    write_text(terminal, "\x1b[2;5r\x1b[1;1H\x1b[99B");
    CHECK(term_cursor(terminal).row == 5);
    term_free(terminal);
}

static void test_decscusr_cursor_style(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    CHECK(term_cursor_blink(terminal));
    write_text(terminal, "\x1b[5 q");
    CHECK(term_cursor_style(terminal) == TERM_CURSOR_BAR);
    CHECK(term_cursor_blink(terminal));
    write_text(terminal, "\x1b[4 q");
    CHECK(term_cursor_style(terminal) == TERM_CURSOR_UNDERLINE);
    CHECK(!term_cursor_blink(terminal));
    write_text(terminal, "\x1b[2 q");
    CHECK(term_cursor_style(terminal) == TERM_CURSOR_BLOCK);
    CHECK(!term_cursor_blink(terminal));
    write_text(terminal, "\x1b[1 q");
    CHECK(term_cursor_blink(terminal));
    write_text(terminal, "\x1b[?12l");
    CHECK(!term_cursor_blink(terminal));
    write_text(terminal, "\x1b[?12h\x1b[?12$p");
    uint8_t mode_output[64];
    size_t mode_length = term_take_output(terminal, mode_output, sizeof(mode_output));
    CHECK(mode_length == sizeof("\x1b[?12;1$y") - 1);
    CHECK(memcmp(mode_output, "\x1b[?12;1$y", mode_length) == 0);
    term_free(terminal);
}

static void test_osc_title_is_bounded_and_sanitized(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    write_text(terminal, "\x1b]2;hello\x01 title\x07");
    CHECK(strcmp(term_title(terminal), "hello title") == 0);
    CHECK((term_take_events(terminal) & TERM_EVENT_TITLE_CHANGED) != 0);
    term_free(terminal);
}

static void test_tab_stops_are_configurable(void)
{
    TermTerminal *terminal = make_terminal(20, 2);
    write_text(terminal, "\t");
    CHECK(term_cursor(terminal).column == 8);
    write_text(terminal, "\x1b[3g\x1b[1;1H\t");
    CHECK(term_cursor(terminal).column == 19);
    write_text(terminal, "\x1b[1;4H\x1bH\x1b[1;1H\t");
    CHECK(term_cursor(terminal).column == 3);
    write_text(terminal, "\x1b[1;4H\x1b[0g\x1b[1;1H\t");
    CHECK(term_cursor(terminal).column == 19);
    term_free(terminal);
}

static void test_sgr_underline_styles(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    write_text(terminal, "\x1b[4:3mx");
    CHECK((term_cell_at(terminal, 0, 0)->attrs & TERM_ATTR_UNDERLINE_CURLY) != 0);
    write_text(terminal, "\x1b[4:5my");
    CHECK((term_cell_at(terminal, 0, 1)->attrs & TERM_ATTR_UNDERLINE_DASHED) != 0);
    write_text(terminal, "\x1b[24mz");
    CHECK((term_cell_at(terminal, 0, 2)->attrs & (TERM_ATTR_UNDERLINE | TERM_ATTR_UNDERLINE_CURLY | TERM_ATTR_UNDERLINE_DASHED)) == 0);
    term_free(terminal);
}

static void test_combining_grapheme_is_one_cell_and_copies_exactly(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    write_text(terminal, "e\xcc\x81x");
    CHECK(term_cursor(terminal).column == 2);
    const TermCell *cell = term_cell_at(terminal, 0, 0);
    CHECK(cell != NULL && cell->width == 1);
    uint32_t scalars[8];
    CHECK(term_cell_grapheme(terminal, cell, scalars, 8) == 2);
    CHECK(scalars[0] == 'e' && scalars[1] == 0x0301);
    uint8_t copied[32];
    size_t required = term_view_copy_text(terminal, 0, 0, 0, 0, 1, copied, sizeof(copied));
    CHECK(required == 4);
    CHECK(memcmp(copied, "e\xcc\x81x", 4) == 0);
    CHECK(term_validate_invariants(terminal));
    term_free(terminal);
}

static void test_zwj_emoji_grapheme_is_one_wide_cell(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    write_text(terminal, "\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x92\xbb");
    CHECK(term_cursor(terminal).column == 2);
    const TermCell *cell = term_cell_at(terminal, 0, 0);
    CHECK(cell != NULL && cell->width == 2);
    CHECK(term_cell_at(terminal, 0, 1)->continuation);
    uint32_t scalars[8];
    CHECK(term_cell_grapheme(terminal, cell, scalars, 8) == 3);
    CHECK(scalars[0] == 0x1f469 && scalars[1] == 0x200d && scalars[2] == 0x1f4bb);
    CHECK(term_validate_invariants(terminal));
    term_free(terminal);
}

static void test_grapheme_references_survive_grid_operations(void)
{
    TermTerminal *terminal = make_terminal(8, 3);
    write_text(terminal, "e\xcc\x81\r\n");
    write_text(terminal, "x\x1b[1;2H\x1b[1@");
    CHECK(term_validate_invariants(terminal));
    write_text(terminal, "\x1b[1;2H\x1b[1P");
    CHECK(term_validate_invariants(terminal));
    CHECK(term_resize(terminal, 6, 2));
    CHECK(term_validate_invariants(terminal));
    write_text(terminal, "\x1b[2J");
    CHECK(term_validate_invariants(terminal));
    term_free(terminal);
}

static void test_control_sequence_breaks_grapheme_cluster(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    write_text(terminal, "e\x1b[H\xcc\x81");
    const TermCell *cell = term_cell_at(terminal, 0, 0);
    uint32_t scalars[8];
    CHECK(term_cell_grapheme(terminal, cell, scalars, 8) == 1);
    CHECK(scalars[0] == 'e');
    CHECK(term_cursor(terminal).column == 0);
    term_free(terminal);
}

static void test_ambiguous_width_is_configurable(void)
{
    TermConfig config = {
        .columns = 8,
        .rows = 2,
        .max_columns = 160,
        .max_rows = 80,
        .scrollback_lines = 100,
        .ambiguous_width_wide = true,
    };
    TermError error = TERM_ERROR_NONE;
    TermTerminal *terminal = term_new(&config, &error);
    CHECK(terminal != NULL && error == TERM_ERROR_NONE);
    write_text(terminal, "\xc2\xa1");
    CHECK(term_cell_at(terminal, 0, 0)->width == 2);
    CHECK(term_cell_at(terminal, 0, 1)->continuation);
    CHECK(term_cursor(terminal).column == 2);
    CHECK(term_validate_invariants(terminal));
    term_free(terminal);
}

static void check_key(TermKey key, uint8_t modifiers, bool application_cursor, const char *expected)
{
    uint8_t encoded[32] = {0};
    size_t length = term_encode_key(key, modifiers, application_cursor, encoded, sizeof(encoded));
    CHECK(length == strlen(expected));
    CHECK(memcmp(encoded, expected, length) == 0);
}

static void test_key_encoding_is_xterm_compatible(void)
{
    check_key(TERM_KEY_UP, 0, false, "\x1b[A");
    check_key(TERM_KEY_UP, 0, true, "\x1bOA");
    check_key(TERM_KEY_LEFT, TERM_KEYMOD_SHIFT | TERM_KEYMOD_CTRL, false, "\x1b[1;6D");
    check_key(TERM_KEY_HOME, TERM_KEYMOD_ALT, false, "\x1b[1;3H");
    check_key(TERM_KEY_DELETE, TERM_KEYMOD_CTRL, false, "\x1b[3;5~");
    check_key(TERM_KEY_TAB, TERM_KEYMOD_SHIFT, false, "\x1b[Z");
    check_key(TERM_KEY_F1, 0, false, "\x1bOP");
    check_key(TERM_KEY_F5, 0, false, "\x1b[15~");
    check_key(TERM_KEY_F12, TERM_KEYMOD_ALT, false, "\x1b[24;3~");
    check_key(TERM_KEY_ENTER, 0, false, "\r");
    check_key(TERM_KEY_BACKSPACE, 0, false, "\x7f");
}

static void test_application_keypad_mode_and_mouse_encoding_modes(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    CHECK((term_modes(terminal) & TERM_MODE_APPLICATION_KEYPAD) == 0);
    write_text(terminal, "\x1b=");
    CHECK((term_modes(terminal) & TERM_MODE_APPLICATION_KEYPAD) != 0);
    write_text(terminal, "\x1b>");
    CHECK((term_modes(terminal) & TERM_MODE_APPLICATION_KEYPAD) == 0);

    write_text(terminal, "\x1b[?1005h\x1b[?1006h");
    CHECK((term_modes(terminal) & TERM_MODE_MOUSE_UTF8) == 0);
    CHECK((term_modes(terminal) & TERM_MODE_MOUSE_SGR) != 0);
    write_text(terminal, "\x1b[?1015h");
    CHECK((term_modes(terminal) & TERM_MODE_MOUSE_SGR) == 0);
    CHECK((term_modes(terminal) & TERM_MODE_MOUSE_URXVT) != 0);
    write_text(terminal, "\x1b[?1016h\x1b[?1016l");
    CHECK((term_modes(terminal) & TERM_MODE_MOUSE_PIXELS) == 0);
    term_free(terminal);
}

static void check_mouse(uint32_t modes, unsigned code, unsigned column, unsigned row, bool release,
                        const uint8_t *expected, size_t expected_length)
{
    uint8_t encoded[32] = {0};
    size_t length = term_encode_mouse(modes, code, column, row, release, encoded, sizeof(encoded));
    CHECK(length == expected_length);
    CHECK(memcmp(encoded, expected, length) == 0);
}

static void test_mouse_encoding_formats(void)
{
    check_mouse(TERM_MODE_MOUSE_CLICK, 0, 1, 1, false,
                (const uint8_t *)"\x1b[M !!", 6);
    check_mouse(TERM_MODE_MOUSE_CLICK | TERM_MODE_MOUSE_SGR, 0, 10, 11, true,
                (const uint8_t *)"\x1b[<0;10;11m", 11);
    check_mouse(TERM_MODE_MOUSE_CLICK | TERM_MODE_MOUSE_URXVT, 0, 10, 11, false,
                (const uint8_t *)"\x1b[32;10;11M", 11);
    check_mouse(TERM_MODE_MOUSE_CLICK | TERM_MODE_MOUSE_UTF8, 0, 100, 1, false,
                (const uint8_t *)"\x1b[M \xc2\x84!", 7);
    uint8_t encoded[8];
    CHECK(term_encode_mouse(TERM_MODE_MOUSE_X10, 0, 1, 1, true, encoded, sizeof(encoded)) == 0);
}

static void test_absolute_line_text_supports_scrollback_and_graphemes(void)
{
    TermTerminal *terminal = make_terminal(6, 2);
    write_text(terminal, "one\r\ntwo\r\nthree\r\nfour");
    CHECK(term_scrollback_count(terminal) > 0);
    uint8_t line[64];
    size_t length = term_line_copy_text(terminal, 0, line, sizeof(line));
    CHECK(length == 3 && memcmp(line, "one", 3) == 0);
    uint32_t total = (uint32_t)term_scrollback_count(terminal) + term_rows(terminal);
    length = term_line_copy_text(terminal, total - 1, line, sizeof(line));
    CHECK(length == 4 && memcmp(line, "four", 4) == 0);

    write_text(terminal, "\x1b[2J\x1b[H" "e\xcc\x81");
    uint32_t first_screen = (uint32_t)term_scrollback_count(terminal);
    length = term_line_copy_text(terminal, first_screen, line, sizeof(line));
    CHECK(length == 3 && memcmp(line, "e\xcc\x81", 3) == 0);
    term_free(terminal);
}

static void test_output_overflow_drops_whole_response_not_partial_sequence(void)
{
    TermTerminal *terminal = make_terminal(20, 4);
    for (unsigned i = 0; i < 600; i++) {
        write_text(terminal, "\x1b[c");
    }
    uint8_t output[8192];
    size_t length = term_take_output(terminal, output, sizeof(output));
    CHECK(length < 4096u);
    CHECK(length % 17u == 0u);
    CHECK((term_take_events(terminal) & TERM_EVENT_OUTPUT_OVERFLOW) != 0);
    term_free(terminal);
}

static void test_clipboard_and_hyperlink_osc_are_not_trusted(void)
{
    TermTerminal *terminal = make_terminal(30, 3);
    write_text(terminal, "\x1b]52;c;aGVsbG8=\x07");
    CHECK(term_title(terminal)[0] == '\0');
    write_text(terminal, "\x1b]8;;https://example.invalid\x07link\x1b]8;;\x07");
    const TermCell *cell = term_cell_at(terminal, 0, 0);
    CHECK(cell != NULL && cell->scalar == 'l');
    uint8_t output[128];
    CHECK(term_take_output(terminal, output, sizeof(output)) == 0);
    term_free(terminal);
}


static void test_modify_other_keys_encoding(void)
{
    uint8_t encoded[64];
    CHECK(term_encode_modified_key('a', TERM_KEYMOD_ALT, 0, encoded, sizeof(encoded)) == 0);
    size_t length = term_encode_modified_key('a', TERM_KEYMOD_ALT, 1, encoded, sizeof(encoded));
    CHECK(length == strlen("\x1b[27;3;97~"));
    CHECK(memcmp(encoded, "\x1b[27;3;97~", length) == 0);
    CHECK(term_encode_modified_key('a', TERM_KEYMOD_CTRL, 1, encoded, sizeof(encoded)) == 0);
    length = term_encode_modified_key('a', TERM_KEYMOD_CTRL, 2, encoded, sizeof(encoded));
    CHECK(length == strlen("\x1b[27;5;97~"));
    CHECK(memcmp(encoded, "\x1b[27;5;97~", length) == 0);
    length = term_encode_modified_key('A', TERM_KEYMOD_CTRL | TERM_KEYMOD_SHIFT, 2, encoded, sizeof(encoded));
    CHECK(length == strlen("\x1b[27;6;65~"));
    CHECK(memcmp(encoded, "\x1b[27;6;65~", length) == 0);
    length = term_encode_modified_key(13, TERM_KEYMOD_SHIFT, 2, encoded, sizeof(encoded));
    CHECK(length == strlen("\x1b[27;2;13~"));
    CHECK(memcmp(encoded, "\x1b[27;2;13~", length) == 0);
    length = term_encode_modified_key(' ', 0, 3, encoded, sizeof(encoded));
    CHECK(length == strlen("\x1b[27;1;32~"));
    CHECK(memcmp(encoded, "\x1b[27;1;32~", length) == 0);

    TermModifiedKeyOptions options = {
        .modify_other_keys = 2,
        .ignore_modifiers = TERM_KEYMOD_SHIFT,
        .format_other_keys = false,
    };
    length = term_encode_modified_key_options('A', TERM_KEYMOD_SHIFT, &options, encoded, sizeof(encoded));
    CHECK(length == strlen("\x1b[27;1;65~"));
    CHECK(memcmp(encoded, "\x1b[27;1;65~", length) == 0);
    options.modify_other_keys = 1;
    options.ignore_modifiers = 0;
    options.format_other_keys = true;
    length = term_encode_modified_key_options('a', TERM_KEYMOD_ALT, &options, encoded, sizeof(encoded));
    CHECK(length == strlen("\x1b[97;3u"));
    CHECK(memcmp(encoded, "\x1b[97;3u", length) == 0);
}

static void test_charset_locking_and_single_shifts(void)
{
    TermTerminal *terminal = make_terminal(10, 3);
    write_text(terminal, "\033)0\016q\017q");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 0x2500u);
    CHECK(term_cell_at(terminal, 0, 1)->scalar == 'q');
    term_free(terminal);

    terminal = make_terminal(10, 3);
    write_text(terminal, "\033*0\033Nqq");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 0x2500u);
    CHECK(term_cell_at(terminal, 0, 1)->scalar == 'q');
    term_free(terminal);

    terminal = make_terminal(10, 3);
    write_text(terminal, "\033+0\033Oqq");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 0x2500u);
    CHECK(term_cell_at(terminal, 0, 1)->scalar == 'q');
    term_free(terminal);

    terminal = make_terminal(10, 3);
    write_text(terminal, "\033)0\016\0337\017\033)B\0338q");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 0x2500u);
    term_free(terminal);
}

static void test_save_restore_restores_rendition_and_origin_mode(void)
{
    TermTerminal *terminal = make_terminal(10, 5);
    write_text(terminal, "\x1b[2;3H\x1b[1;31m\0337");
    write_text(terminal, "\x1b[0m\x1b[1;1H");
    write_text(terminal, "\0338X");
    const TermCell *cell = term_cell_at(terminal, 1, 2);
    CHECK(cell != NULL && cell->scalar == 'X');
    CHECK((cell->attrs & TERM_ATTR_BOLD) != 0);
    TermColor cell_color = term_color_unpack(cell->foreground);
    CHECK(cell_color.kind == TERM_COLOR_INDEXED && cell_color.index == 1);
    CHECK(term_cursor(terminal).row == 1);
    CHECK(term_cursor(terminal).column == 3);
    term_free(terminal);

    terminal = make_terminal(10, 5);
    write_text(terminal, "\x1b[2;4r\x1b[?6h\0337\x1b[?6l\0338\x1b[1;1HA");
    cell = term_cell_at(terminal, 1, 0);
    const TermCell *top = term_cell_at(terminal, 0, 0);
    CHECK(cell != NULL && cell->scalar == 'A');
    CHECK(top == NULL || top->scalar != 'A');
    term_free(terminal);
}

static void test_xtgettcap_reports_capabilities(void)
{
    TermTerminal *terminal = make_terminal(10, 3);
    uint8_t output[512];
    /* query "TN" (hex 544e) */
    write_text(terminal, "\033P+q544e\033\\");
    size_t length = term_take_output(terminal, output, sizeof(output) - 1);
    output[length] = 0;
    /* expect DCS 1 + r <hexname>=<hexvalue of "niatemu"> */
    CHECK(strstr((char *)output, "\033P1+r544e=") != NULL);
    CHECK(strstr((char *)output, "6e696174656d75") != NULL); /* niatemu */
    CHECK(strstr((char *)output, "\033\\") != NULL);
    term_free(terminal);

    /* colors capability reports truecolor count */
    terminal = make_terminal(10, 3);
    write_text(terminal, "\033P+q436f\033\\"); /* "Co" */
    length = term_take_output(terminal, output, sizeof(output) - 1);
    output[length] = 0;
    CHECK(strstr((char *)output, "\033P1+r436f=") != NULL);
    CHECK(strstr((char *)output, "3136373737323136") != NULL); /* "16777216" */
    term_free(terminal);

    /* unknown capability yields failure response echoing only the name */
    terminal = make_terminal(10, 3);
    write_text(terminal, "\033P+q5858585858\033\\"); /* "XXXXX" */
    length = term_take_output(terminal, output, sizeof(output) - 1);
    output[length] = 0;
    CHECK(strstr((char *)output, "\033P0+r5858585858\033\\") != NULL);
    term_free(terminal);
}

static void test_sgr58_underline_color_is_consumed_without_attribute_leak(void)
{
    TermTerminal *terminal = make_terminal(10, 3);
    /* 58;2;r;g;b must consume the colorspace+channels: without correct consumption
       the 2 would be misread as SGR faint and 255/0/0 as further attributes. */
    write_text(terminal, "\033[58;2;255;0;0m");
    write_text(terminal, "\033[1mX");
    const TermCell *cell = term_view_cell_at(terminal, 0, 0, 0);
    CHECK(cell != NULL && cell->scalar == 'X');
    CHECK((cell->attrs & TERM_ATTR_BOLD) != 0);
    CHECK((cell->attrs & TERM_ATTR_FAINT) == 0);
    CHECK((cell->attrs & TERM_ATTR_INVERSE) == 0);
    term_free(terminal);

    /* indexed form 58;5;n consumes the index */
    terminal = make_terminal(10, 3);
    write_text(terminal, "\033[58;5;196;1mY");
    cell = term_view_cell_at(terminal, 0, 0, 0);
    CHECK(cell != NULL && cell->scalar == 'Y');
    CHECK((cell->attrs & TERM_ATTR_BOLD) != 0);
    CHECK((cell->attrs & TERM_ATTR_FAINT) == 0);
    term_free(terminal);

    /* colon subparameter form is consumed as one unit */
    terminal = make_terminal(10, 3);
    write_text(terminal, "\033[58:2::255:0:0;4mZ");
    cell = term_view_cell_at(terminal, 0, 0, 0);
    CHECK(cell != NULL && cell->scalar == 'Z');
    CHECK((cell->attrs & TERM_ATTR_UNDERLINE) != 0);
    CHECK((cell->attrs & TERM_ATTR_FAINT) == 0);
    term_free(terminal);
}

static void test_rectangular_copy(void)
{
    TermTerminal *terminal = make_terminal(10, 3);
    write_text(terminal, "aaaaaaaaaa\r\nbbbbbbbbbb\r\ncccccccccc");
    uint8_t copy[64];
    /* columns 2-4 across rows 0-2 -> "aaa\nbbb\nccc" */
    size_t length = term_logical_copy_rectangular(terminal, 0, 2, 2, 4, copy, sizeof(copy));
    CHECK(length == 11);
    CHECK(memcmp(copy, "aaa\nbbb\nccc", 11) == 0);
    /* reversed corners normalize */
    length = term_logical_copy_rectangular(terminal, 2, 4, 0, 2, copy, sizeof(copy));
    CHECK(length == 11);
    CHECK(memcmp(copy, "aaa\nbbb\nccc", 11) == 0);
    term_free(terminal);

    /* sparse rows: trailing blanks trimmed per row */
    terminal = make_terminal(10, 3);
    write_text(terminal, "ab\r\ncd\r\nefgh");
    length = term_logical_copy_rectangular(terminal, 0, 0, 2, 3, copy, sizeof(copy));
    CHECK(memcmp(copy, "ab\ncd\nefgh", 10) == 0);
    term_free(terminal);
}

static void test_wrapped_lines_copy_as_one_logical_line(void)
{
    TermTerminal *terminal = make_terminal(5, 3);
    write_text(terminal, "abcdef");
    uint8_t copy[32];
    size_t length = term_logical_copy_text(terminal, 0, 0, 1, 4, copy, sizeof(copy));
    CHECK(length == 6);
    CHECK(memcmp(copy, "abcdef", 6) == 0);
    term_free(terminal);

    terminal = make_terminal(5, 3);
    write_text(terminal, "abc\r\ndef");
    length = term_logical_copy_text(terminal, 0, 0, 1, 4, copy, sizeof(copy));
    CHECK(length == 7);
    CHECK(memcmp(copy, "abc\ndef", 7) == 0);
    term_free(terminal);

    terminal = make_terminal(5, 2);
    write_text(terminal, "abcdefghijklmno");
    length = term_logical_copy_text(terminal, 0, 0, 1, 4, copy, sizeof(copy));
    CHECK(length == 10);
    CHECK(memcmp(copy, "abcdefghij", 10) == 0);
    term_free(terminal);
}

static void test_reverse_wrap_requires_wrapped_previous_line(void)
{
    TermTerminal *terminal = make_terminal(5, 3);
    write_text(terminal, "abcdef\r\x08");
    CHECK(term_cursor(terminal).row == 1 && term_cursor(terminal).column == 0);
    term_free(terminal);

    terminal = make_terminal(5, 3);
    write_text(terminal, "\x1b[?45habcdef\r\x08");
    CHECK(term_cursor(terminal).row == 0 && term_cursor(terminal).column == 4);
    term_free(terminal);

    terminal = make_terminal(5, 3);
    write_text(terminal, "\x1b[?45habc\r\ndef\r\x08");
    CHECK(term_cursor(terminal).row == 1 && term_cursor(terminal).column == 0);
    term_free(terminal);

    terminal = make_terminal(5, 3);
    write_text(terminal, "\x1b[?1045h\x1b[2;1H\x08");
    CHECK(term_cursor(terminal).row == 0 && term_cursor(terminal).column == 4);
    write_text(terminal, "\x1b[1;1H\x08");
    CHECK(term_cursor(terminal).row == 2 && term_cursor(terminal).column == 4);
    term_free(terminal);
}

static void test_left_right_margins(void)
{
    TermTerminal *terminal = make_terminal(10, 4);
    write_text(terminal, "\x1b[?69h\x1b[3;6s");
    CHECK((term_modes(terminal) & TERM_MODE_LEFT_RIGHT_MARGINS) != 0);
    CHECK(term_cursor(terminal).row == 0 && term_cursor(terminal).column == 0);

    write_text(terminal, "\x1b[1;3Habcdef");
    CHECK(term_cell_at(terminal, 0, 2)->scalar == 'a');
    CHECK(term_cell_at(terminal, 0, 5)->scalar == 'd');
    CHECK(term_cell_at(terminal, 1, 2)->scalar == 'e');
    CHECK(term_cell_at(terminal, 1, 3)->scalar == 'f');
    CHECK(term_cursor(terminal).row == 1 && term_cursor(terminal).column == 4);
    term_free(terminal);

    terminal = make_terminal(10, 4);
    write_text(terminal, "\x1b[?69h\x1b[3;6s\x1b[1;5H\ra");
    CHECK(term_cell_at(terminal, 0, 2)->scalar == 'a');
    write_text(terminal, "\x1b[1;9H\rb");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 'b');
    term_free(terminal);

    terminal = make_terminal(10, 4);
    write_text(terminal, "\x1b[?69h\x1b[3;6s\x1b[?6h\x1b[1;1H");
    CHECK(term_cursor(terminal).row == 0 && term_cursor(terminal).column == 2);
    term_free(terminal);

    terminal = make_terminal(10, 4);
    write_text(terminal, "abcdefghij\x1b[?69h\x1b[3;6s\x1b[1;3H\x1b[@");
    CHECK(term_cell_at(terminal, 0, 2)->scalar == ' ');
    CHECK(term_cell_at(terminal, 0, 3)->scalar == 'c');
    CHECK(term_cell_at(terminal, 0, 5)->scalar == 'e');
    CHECK(term_cell_at(terminal, 0, 6)->scalar == 'g');
    write_text(terminal, "\x1b[P");
    CHECK(term_cell_at(terminal, 0, 2)->scalar == 'c');
    term_free(terminal);
}

static void test_protected_selective_erase(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    write_text(terminal, "\x1b[1\"qAB\x1b[0\"qCD\x1b[1;1H\x1b[?2K");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 'A');
    CHECK(term_cell_at(terminal, 0, 1)->scalar == 'B');
    CHECK(term_cell_at(terminal, 0, 2)->scalar == ' ');
    CHECK(term_cell_at(terminal, 0, 3)->scalar == ' ');
    CHECK((term_cell_at(terminal, 0, 0)->attrs & TERM_ATTR_PROTECTED) != 0);
    term_free(terminal);

    terminal = make_terminal(5, 2);
    write_text(terminal, "one\ntwo\nthree\nfour");
    CHECK(term_scrollback_count(terminal) > 0);
    write_text(terminal, "\x1b[3J");
    CHECK(term_scrollback_count(terminal) == 0);
    term_free(terminal);
}

static void test_horizontal_column_shifting(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    write_text(terminal, "abcdefgh\x1b[2;1HABCDEFGH");
    write_text(terminal, "\x1b[1;1H\x1b[1 @");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 'b');
    CHECK(term_cell_at(terminal, 0, 6)->scalar == 'h');
    CHECK(term_cell_at(terminal, 0, 7)->scalar == ' ');
    CHECK(term_cell_at(terminal, 1, 0)->scalar == 'B');
    write_text(terminal, "\x1b[1 A");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == ' ');
    CHECK(term_cell_at(terminal, 0, 1)->scalar == 'b');
    CHECK(term_cell_at(terminal, 0, 7)->scalar == 'h');
    term_free(terminal);

    terminal = make_terminal(8, 3);
    write_text(terminal, "abcdefgh\x1b[2;1HABCDEFGH\x1b[2;3r\x1b[2;1H\x1b[1 @");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 'a');
    CHECK(term_cell_at(terminal, 1, 0)->scalar == 'B');
    term_free(terminal);
}

static void test_decrqss_reports_exact_state(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    write_text(terminal, "\x1bP$qr\x1b\\\x1bP$qm\x1b\\\x1bP$q q\x1b\\\x1bP$q>1m\x1b\\\x1bP$q>4f\x1b\\\x1bP$qinvalid\x1b\\");
    uint8_t output[512];
    size_t length = term_take_output(terminal, output, sizeof(output));
    const uint8_t expected[] =
        "\x1bP1$r1;2r\x1b\\"
        "\x1bP1$r0m\x1b\\"
        "\x1bP1$r1 q\x1b\\"
        "\x1bP1$r>1;2m\x1b\\"
        "\x1bP1$r>4f\x1b\\"
        "\x1bP0$r\x1b\\";
    CHECK(length == sizeof(expected) - 1);
    CHECK(memcmp(output, expected, length) == 0);

    write_text(terminal, "\x1b[1\"q\x1bP$q\"q\x1b\\");
    length = term_take_output(terminal, output, sizeof(output));
    const uint8_t protected_expected[] = "\x1bP1$r1\"q\x1b\\";
    CHECK(length == sizeof(protected_expected) - 1);
    CHECK(memcmp(output, protected_expected, length) == 0);
    term_free(terminal);
}

static void test_rectangular_area_operations(void)
{
    TermTerminal *terminal = make_terminal(6, 3);
    write_text(terminal, "abcdef\x1b[2;1Hghijkl\x1b[3;1Hmnopqr");
    write_text(terminal, "\x1b[1;2;2;4$z");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 'a');
    CHECK(term_cell_at(terminal, 0, 1)->scalar == ' ');
    CHECK(term_cell_at(terminal, 0, 3)->scalar == ' ');
    CHECK(term_cell_at(terminal, 0, 4)->scalar == 'e');
    CHECK(term_cell_at(terminal, 1, 1)->scalar == ' ');
    CHECK(term_cell_at(terminal, 1, 4)->scalar == 'k');

    write_text(terminal, "\x1b[88;2;3;3;4$x");
    CHECK(term_cell_at(terminal, 1, 2)->scalar == 'X');
    CHECK(term_cell_at(terminal, 2, 2)->scalar == 'X');
    CHECK(term_cell_at(terminal, 2, 3)->scalar == 'X');
    CHECK(term_cell_at(terminal, 2, 4)->scalar == 'q');

    write_text(terminal, "\x1b[1;1;1;3;1;3;1;1$v");
    CHECK(term_cell_at(terminal, 2, 0)->scalar == 'a');
    CHECK(term_cell_at(terminal, 2, 1)->scalar == ' ');
    CHECK(term_cell_at(terminal, 2, 2)->scalar == ' ');
    term_free(terminal);

    terminal = make_terminal(4, 1);
    write_text(terminal, "\x1b[1mA\x1b[0m\x1b[2*x\x1b[1;1;1;1;7$t");
    CHECK((term_cell_at(terminal, 0, 0)->attrs & TERM_ATTR_INVERSE) != 0);
    write_text(terminal, "\x1b[1;1;1;1;4$r");
    CHECK((term_cell_at(terminal, 0, 0)->attrs & TERM_ATTR_UNDERLINE) != 0);
    term_free(terminal);

    terminal = make_terminal(4, 1);
    write_text(terminal, "\x1b[1\"qAB\x1b[0\"qCD\x1b[1;1;1;4${");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 'A');
    CHECK(term_cell_at(terminal, 0, 1)->scalar == 'B');
    CHECK(term_cell_at(terminal, 0, 2)->scalar == ' ');
    CHECK(term_cell_at(terminal, 0, 3)->scalar == ' ');
    term_free(terminal);
}

static void test_sgr_push_pop_stack(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    write_text(terminal, "\x1b[1m\x1b[#{\x1b[0m\x1b[#}A");
    CHECK((term_cell_at(terminal, 0, 0)->attrs & TERM_ATTR_BOLD) != 0);

    write_text(terminal, "\x1b[2;1H\x1b[22m\x1b[3m\x1b[31m\x1b[30#{\x1b[23m\x1b[32m\x1b[#}B");
    const TermCell *cell = term_cell_at(terminal, 1, 0);
    CHECK(cell->scalar == 'B');
    TermColor cell_color = term_color_unpack(cell->foreground);
    CHECK(cell_color.kind == TERM_COLOR_INDEXED && cell_color.index == 1);
    CHECK((cell->attrs & TERM_ATTR_ITALIC) == 0);

    write_text(terminal, "\x1b[1;4H\x1b[21m\x1b[4#{\x1b[24m\x1b[#}D");
    CHECK((term_cell_at(terminal, 0, 3)->attrs & TERM_ATTR_UNDERLINE_DOUBLE) != 0);

    write_text(terminal, "\x1b[1;2H\x1b[1\"q\x1b[0mC");
    CHECK((term_cell_at(terminal, 0, 1)->attrs & TERM_ATTR_PROTECTED) != 0);
    term_free(terminal);
}

static void test_column_insert_delete_and_indexing(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    write_text(terminal, "abcdefgh\x1b[2;1HABCDEFGH");
    write_text(terminal, "\x1b[1;3H\x1b[2'}");
    CHECK(term_cell_at(terminal, 0, 2)->scalar == ' ');
    CHECK(term_cell_at(terminal, 0, 4)->scalar == 'c');
    CHECK(term_cell_at(terminal, 0, 7)->scalar == 'f');
    CHECK(term_cell_at(terminal, 1, 4)->scalar == 'C');
    write_text(terminal, "\x1b[2'~");
    CHECK(term_cell_at(terminal, 0, 2)->scalar == 'c');
    CHECK(term_cell_at(terminal, 0, 6)->scalar == ' ');
    term_free(terminal);

    terminal = make_terminal(8, 1);
    write_text(terminal, "abcdefgh\x1b[1;1H\x1b""6");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == ' ');
    CHECK(term_cell_at(terminal, 0, 1)->scalar == 'a');
    term_free(terminal);

    terminal = make_terminal(8, 1);
    write_text(terminal, "abcdefgh\x1b[1;8H\x1b""9");
    CHECK(term_cell_at(terminal, 0, 6)->scalar == 'h');
    CHECK(term_cell_at(terminal, 0, 7)->scalar == ' ');
    term_free(terminal);
}

static void test_left_right_margin_partial_scrolling(void)
{
    TermTerminal *terminal = make_terminal(8, 3);
    write_text(terminal, "aaaaaaaa\x1b[2;1Hbbbbbbbb\x1b[3;1Hcccccccc");
    write_text(terminal, "\x1b[?69h\x1b[3;6s\x1b[S");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 'a');
    CHECK(term_cell_at(terminal, 0, 2)->scalar == 'b');
    CHECK(term_cell_at(terminal, 0, 6)->scalar == 'a');
    CHECK(term_cell_at(terminal, 1, 0)->scalar == 'b');
    CHECK(term_cell_at(terminal, 1, 2)->scalar == 'c');
    CHECK(term_cell_at(terminal, 1, 6)->scalar == 'b');
    CHECK(term_cell_at(terminal, 2, 0)->scalar == 'c');
    CHECK(term_cell_at(terminal, 2, 2)->scalar == ' ');
    CHECK(term_cell_at(terminal, 2, 6)->scalar == 'c');
    write_text(terminal, "\x1b[T");
    CHECK(term_cell_at(terminal, 0, 2)->scalar == ' ');
    CHECK(term_cell_at(terminal, 1, 2)->scalar == 'b');
    CHECK(term_cell_at(terminal, 2, 2)->scalar == 'c');
    term_free(terminal);

    terminal = make_terminal(8, 3);
    write_text(terminal, "aaaaaaaa\x1b[2;1Hbbbbbbbb\x1b[3;1Hcccccccc");
    write_text(terminal, "\x1b[?69h\x1b[3;6s\x1b[1;3H\x1b[L");
    CHECK(term_cell_at(terminal, 0, 0)->scalar == 'a');
    CHECK(term_cell_at(terminal, 0, 2)->scalar == ' ');
    CHECK(term_cell_at(terminal, 1, 2)->scalar == 'a');
    CHECK(term_cell_at(terminal, 1, 0)->scalar == 'b');
    CHECK(term_cursor(terminal).column == 2);
    write_text(terminal, "\x1b[M");
    CHECK(term_cell_at(terminal, 0, 2)->scalar == 'a');
    term_free(terminal);
}

static void test_private_mode_save_restore_and_report(void)
{
    TermTerminal *terminal = make_terminal(10, 4);
    CHECK((term_modes(terminal) & TERM_MODE_AUTOWRAP) != 0);
    write_text(terminal, "\x1b[?7s\x1b[?7l");
    CHECK((term_modes(terminal) & TERM_MODE_AUTOWRAP) == 0);
    write_text(terminal, "\x1b[?7r");
    CHECK((term_modes(terminal) & TERM_MODE_AUTOWRAP) != 0);

    write_text(terminal, "\x1b[?25s\x1b[?25l");
    CHECK((term_modes(terminal) & TERM_MODE_CURSOR_VISIBLE) == 0);
    write_text(terminal, "\x1b[?25r");
    CHECK((term_modes(terminal) & TERM_MODE_CURSOR_VISIBLE) != 0);

    write_text(terminal, "\x1b[?7$p\x1b[?999$p");
    uint8_t output[128];
    size_t length = term_take_output(terminal, output, sizeof(output));
    const uint8_t expected[] = "\x1b[?7;1$y\x1b[?999;0$y";
    CHECK(length == sizeof(expected) - 1);
    CHECK(memcmp(output, expected, length) == 0);
    term_free(terminal);
}

static void test_key_category_modifier_encoding(void)
{
    uint8_t encoded[64];
    size_t length = term_encode_key(TERM_KEY_UP, TERM_KEYMOD_SHIFT, false, encoded, sizeof(encoded));
    CHECK(length == strlen("\x1b[1;2A"));
    CHECK(memcmp(encoded, "\x1b[1;2A", length) == 0);

    TermSpecialKeyOptions options = {
        .modify_cursor_keys = 0,
        .modify_function_keys = 2,
        .ignore_cursor_modifiers = 0,
        .ignore_function_modifiers = 0,
        .format_cursor_keys = false,
        .format_function_keys = false,
    };
    length = term_encode_key_options(TERM_KEY_UP, TERM_KEYMOD_SHIFT, false, &options, encoded, sizeof(encoded));
    CHECK(length == strlen("\x1b[2A"));
    CHECK(memcmp(encoded, "\x1b[2A", length) == 0);

    options.modify_cursor_keys = 3;
    length = term_encode_key_options(TERM_KEY_UP, TERM_KEYMOD_SHIFT, false, &options, encoded, sizeof(encoded));
    CHECK(length == strlen("\x1b[>1;2A"));
    CHECK(memcmp(encoded, "\x1b[>1;2A", length) == 0);

    options.modify_cursor_keys = -1;
    length = term_encode_key_options(TERM_KEY_UP, TERM_KEYMOD_SHIFT, false, &options, encoded, sizeof(encoded));
    CHECK(length == strlen("\x1b[A"));
    CHECK(memcmp(encoded, "\x1b[A", length) == 0);

    options.modify_cursor_keys = 4;
    length = term_encode_key_options(TERM_KEY_UP, TERM_KEYMOD_SHIFT, false, &options, encoded, sizeof(encoded));
    CHECK(length == strlen("\x1b[27;2;57938~"));
    CHECK(memcmp(encoded, "\x1b[27;2;57938~", length) == 0);

    options.format_cursor_keys = true;
    length = term_encode_key_options(TERM_KEY_UP, TERM_KEYMOD_SHIFT, false, &options, encoded, sizeof(encoded));
    CHECK(length == strlen("\x1b[57938;2u"));
    CHECK(memcmp(encoded, "\x1b[57938;2u", length) == 0);

    options.format_cursor_keys = false;
    options.modify_function_keys = 4;
    length = term_encode_key_options(TERM_KEY_F1, TERM_KEYMOD_CTRL, false, &options, encoded, sizeof(encoded));
    CHECK(length == strlen("\x1b[27;5;58046~"));
    CHECK(memcmp(encoded, "\x1b[27;5;58046~", length) == 0);

    length = term_encode_xterm_keysym(0xffb1u, TERM_KEYMOD_ALT, false, encoded, sizeof(encoded));
    CHECK(length == strlen("\x1b[27;3;58033~"));
    CHECK(memcmp(encoded, "\x1b[27;3;58033~", length) == 0);
    length = term_encode_xterm_keysym(0xff1bu, 0, true, encoded, sizeof(encoded));
    CHECK(length == strlen("\x1b[57883;1u"));
    CHECK(memcmp(encoded, "\x1b[57883;1u", length) == 0);
}

static void test_xtmodkeys_key_categories_are_stateful(void)
{
    TermTerminal *terminal = make_terminal(10, 3);
    CHECK(term_modify_key_mode(terminal, TERM_KEY_CATEGORY_CURSOR) == 2);
    CHECK(term_modify_key_mode(terminal, TERM_KEY_CATEGORY_FUNCTION) == 2);
    CHECK(term_modify_key_mode(terminal, TERM_KEY_CATEGORY_KEYPAD) == 0);

    write_text(terminal, "\x1b[>1;0m\x1b[>2;3:4m\x1b[>1;1f\x1b[>3;4m\x1b[>6;4m\x1b[>7;4m");
    CHECK(term_modify_key_mode(terminal, TERM_KEY_CATEGORY_CURSOR) == 0);
    CHECK(term_modify_key_mode(terminal, TERM_KEY_CATEGORY_FUNCTION) == 3);
    CHECK(term_modify_key_ignore(terminal, TERM_KEY_CATEGORY_FUNCTION) == 4);
    CHECK(term_format_key_mode(terminal, TERM_KEY_CATEGORY_CURSOR) == 1);
    CHECK(term_modify_key_mode(terminal, TERM_KEY_CATEGORY_KEYPAD) == 4);
    CHECK(term_modify_key_mode(terminal, TERM_KEY_CATEGORY_MODIFIER) == 4);
    CHECK(term_modify_key_mode(terminal, TERM_KEY_CATEGORY_SPECIAL) == 4);

    write_text(terminal, "\x1b[?1m\x1b[?2m\x1b[>1g");
    uint8_t output[128];
    size_t length = term_take_output(terminal, output, sizeof(output));
    const char expected[] = "\x1b[>1;0m\x1b[>2;3:4m\x1b[>1;1f";
    CHECK(length == strlen(expected));
    CHECK(memcmp(output, expected, length) == 0);

    write_text(terminal, "\x1b[>1n");
    CHECK(term_modify_key_mode(terminal, TERM_KEY_CATEGORY_CURSOR) == -1);
    write_text(terminal, "\x1b[>m\x1b[>f");
    CHECK(term_modify_key_mode(terminal, TERM_KEY_CATEGORY_CURSOR) == 2);
    CHECK(term_modify_key_mode(terminal, TERM_KEY_CATEGORY_FUNCTION) == 2);
    CHECK(term_format_key_mode(terminal, TERM_KEY_CATEGORY_CURSOR) == 0);
    term_free(terminal);
}

static void test_xtmodkeys_is_not_sgr_and_reports_state(void)
{
    TermTerminal *terminal = make_terminal(10, 3);
    write_text(terminal, "\x1b[>4;2m");
    CHECK(term_modify_other_keys(terminal) == 2);
    write_text(terminal, "x");
    const TermCell *cell = term_cell_at(terminal, 0, 0);
    CHECK(cell->scalar == 'x');
    CHECK(cell->attrs == TERM_ATTR_NONE);
    write_text(terminal, "\x1b[?4m");
    uint8_t output[64];
    size_t length = term_take_output(terminal, output, sizeof(output));
    CHECK(length == strlen("\x1b[>4;2m"));
    CHECK(memcmp(output, "\x1b[>4;2m", length) == 0);
    write_text(terminal, "\x1b[>4m");
    CHECK(term_modify_other_keys(terminal) == 0);

    write_text(terminal, "\x1b[>4;2:1m");
    CHECK(term_modify_other_keys(terminal) == 2);
    CHECK(term_modify_other_keys_ignore(terminal) == 1);
    write_text(terminal, "\x1b[?4m");
    length = term_take_output(terminal, output, sizeof(output));
    CHECK(length == strlen("\x1b[>4;2:1m"));
    CHECK(memcmp(output, "\x1b[>4;2:1m", length) == 0);

    write_text(terminal, "\x1b[>4;1f");
    CHECK(term_format_other_keys(terminal) == 1);
    write_text(terminal, "\x1b[>4g");
    length = term_take_output(terminal, output, sizeof(output));
    CHECK(length == strlen("\x1b[>4;1f"));
    CHECK(memcmp(output, "\x1b[>4;1f", length) == 0);
    write_text(terminal, "\x1b[>4f");
    CHECK(term_format_other_keys(terminal) == 0);
    term_free(terminal);
}


static void test_logical_selection_copy_uses_stable_scrollback_positions(void)
{
    TermTerminal *terminal = make_terminal(8, 2);
    write_text(terminal, "aa\r\nbb\r\ncc\r\ndd");
    CHECK(term_scrollback_count(terminal) > 0);
    CHECK(term_scrollback_epoch(terminal) >= term_scrollback_count(terminal));
    uint8_t copied[64];
    size_t length = term_logical_copy_text(terminal, 0, 0, 1, 1, copied, sizeof(copied));
    CHECK(length == 5);
    CHECK(memcmp(copied, "aa\nbb", 5) == 0);
    uint32_t last = (uint32_t)term_scrollback_count(terminal) + term_rows(terminal) - 1u;
    length = term_logical_copy_text(terminal, last, 0, last, 1, copied, sizeof(copied));
    CHECK(length == 2);
    CHECK(memcmp(copied, "dd", 2) == 0);
    term_free(terminal);
}


static void test_hyperlink_osc8_is_bounded_cell_metadata(void)
{
    TermTerminal *terminal = make_terminal(30, 3);
    write_text(terminal, "\x1b]8;;https://example.invalid/\x07link\x1b]8;;\x07plain");
    const TermCell *linked = term_cell_at(terminal, 0, 0);
    const TermCell *plain = term_cell_at(terminal, 0, 4);
    CHECK(linked != NULL && linked->scalar == 'l');
    CHECK(term_cell_hyperlink(terminal, linked) != NULL);
    CHECK(strcmp(term_cell_hyperlink(terminal, linked), "https://example.invalid/") == 0);
    CHECK(plain != NULL && plain->scalar == 'p');
    CHECK(term_cell_hyperlink(terminal, plain) == NULL);
    CHECK(term_validate_invariants(terminal));
    write_text(terminal, "\x1b[H\x1b[J");
    CHECK(term_validate_invariants(terminal));
    term_free(terminal);
}

static void test_hyperlink_rejects_unsafe_or_truncated_uri(void)
{
    TermTerminal *terminal = make_terminal(30, 3);
    write_text(terminal, "\x1b]8;;file:///etc/passwd\x07x");
    CHECK(term_cell_hyperlink(terminal, term_cell_at(terminal, 0, 0)) == NULL);
    write_text(terminal, "\x1b]8;;https://example.invalid/a space\x07y");
    CHECK(term_cell_hyperlink(terminal, term_cell_at(terminal, 0, 1)) == NULL);
    CHECK(term_validate_invariants(terminal));
    term_free(terminal);
}

int main(void)
{
    test_plain_text();
    test_run_boundaries();
    test_newline_and_carriage_return();
    test_csi_cursor_and_erase();
    test_sgr_is_visible_in_written_cells();
    test_scrollback_is_bounded();
    test_wide_utf8();
    test_invalid_utf8_becomes_replacement();
    test_osc52_stores_bounded_validated_clipboard_request();
    test_osc52_rejects_invalid_base64_utf8_and_queries();
    test_ecma_horizontal_vertical_position_aliases();
    test_stream_rectangle_attributes_wrap_and_skip_undrawn_cells();
    test_exact_rectangle_attributes_fill_undrawn_cells();
    test_repeat_preceding_graphic();
    test_repeat_preceding_grapheme_cluster();
    test_device_attributes_response();
    test_sgr21_double_underline();
    test_overline_sgr_attribute();
    test_shell_integration_prompt_marks();
    test_desktop_notifications();
    test_osc7_working_directory();
    test_color_scheme_reports();
    test_command_output_range();
    test_kitty_keyboard_control();
    test_palette_color_stack();
    test_theme_seed_never_clobbers_application_palette();
    test_seeding_is_idempotent_and_resize_stable();
    test_rectangle_sgr_report();
    test_decscpp_column_selection();
    test_rectangle_checksum_report();
    test_tab_stop_report();
    test_displayed_extent_and_terminal_parameter_reports();
    test_readonly_unicode_width_modes();
    test_xtmargins_options();
    test_select_to_clipboard_mode();
    test_bell_window_modes();
    test_delete_key_mode1037();
    test_keyboard_action_and_newline_modes();
    test_mode67_controls_backarrow_key();
    test_low_mode_reset_preserves_high_mode_bits();
    test_mode66_controls_application_keypad();
    test_mode1046_gates_alternate_screen_switching();
    test_synchronized_output_mode_state_and_completion_event();
    test_resize_growth_before_first_alternate_screen_entry();
    test_resize_shared_unicode_history();
    test_repeated_horizontal_reflow_preserves_text_order();
    test_deccolm_requires_permission_and_reports_size_change();
    test_deccolm_no_clear_mode_preserves_content();
    test_dynamic_colors_set_query_and_reset();
    test_window_size_and_title_reports_and_title_stack();
    test_resize_clamps_cursor();
    test_vertical_resize_preserves_bottom_and_restores_scrollback();
    test_horizontal_resize_reflows_wrapped_lines();
    test_horizontal_resize_reflows_scrollback();
    test_resize_never_leaves_half_wide_glyph();
    test_insert_delete_cells_keep_wide_glyph_invariant();
    test_scrollback_preserves_oldest_visible_lines();
    test_alternate_screen_preserves_normal_screen();
    test_alternate_screen_does_not_write_scrollback();
    test_1049_restores_saved_cursor();
    test_1047_exit_clears_alternate_screen();
    test_autowrap_can_be_disabled();
    test_true_color_semicolon_and_colon();
    test_strings_and_charset_sequences_are_consumed();
    test_malformed_csi_is_ignored_without_losing_following_input();
    test_empty_csi_parameters_and_decaln();
    test_insert_mode_shifts_existing_cells();
    test_scrolled_view_maps_scrollback_then_screen();
    test_dec_graphics_charset_maps_line_drawing();
    test_copy_text_from_view_selection();
    test_copy_text_includes_scrolled_rows_and_wide_scalars();
    test_origin_mode_addresses_cursor_within_scroll_region();
    test_cursor_vertical_movement_ignores_scroll_region_without_origin_mode();
    test_decscusr_cursor_style();
    test_osc_title_is_bounded_and_sanitized();
    test_tab_stops_are_configurable();
    test_sgr_underline_styles();
    test_combining_grapheme_is_one_cell_and_copies_exactly();
    test_zwj_emoji_grapheme_is_one_wide_cell();
    test_grapheme_references_survive_grid_operations();
    test_control_sequence_breaks_grapheme_cluster();
    test_ambiguous_width_is_configurable();
    test_key_encoding_is_xterm_compatible();
    test_application_keypad_mode_and_mouse_encoding_modes();
    test_mouse_encoding_formats();
    test_absolute_line_text_supports_scrollback_and_graphemes();
    test_output_overflow_drops_whole_response_not_partial_sequence();
    test_clipboard_and_hyperlink_osc_are_not_trusted();
    test_modify_other_keys_encoding();
    test_charset_locking_and_single_shifts();
    test_save_restore_restores_rendition_and_origin_mode();
    test_reverse_wrap_requires_wrapped_previous_line();
    test_xtgettcap_reports_capabilities();
    test_sgr58_underline_color_is_consumed_without_attribute_leak();
    test_rectangular_copy();
    test_wrapped_lines_copy_as_one_logical_line();
    test_left_right_margins();
    test_sgr_push_pop_stack();
    test_decrqss_reports_exact_state();
    test_rectangular_area_operations();
    test_protected_selective_erase();
    test_column_insert_delete_and_indexing();
    test_horizontal_column_shifting();
    test_left_right_margin_partial_scrolling();
    test_private_mode_save_restore_and_report();
    test_key_category_modifier_encoding();
    test_xtmodkeys_key_categories_are_stateful();
    test_xtmodkeys_is_not_sgr_and_reports_state();
    test_logical_selection_copy_uses_stable_scrollback_positions();
    test_hyperlink_osc8_is_bounded_cell_metadata();
    test_hyperlink_rejects_unsafe_or_truncated_uri();
    puts("termcore behavior tests passed");
    return 0;
}
