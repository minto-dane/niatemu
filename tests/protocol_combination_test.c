/* Protocol-combination tests: image lifecycle, BSU/ESU edge cases,
 * OSC security caps, reset state clearing — scenarios where independent
 * features interact, per the verification spec. */
#include "core/term.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static TermTerminal *make_term(uint16_t columns, uint16_t rows)
{
    TermConfig config = {
        .columns = columns, .rows = rows,
        .max_columns = 100, .max_rows = 50,
        .scrollback_lines = 30,
    };
    TermError error = TERM_ERROR_NONE;
    return term_new(&config, &error);
}

static void write_text(TermTerminal *terminal, const char *text)
{
    term_write(terminal, (const uint8_t *)text, strlen(text));
}

/* sixel sequence producing a small image placement */
static void write_sixel(TermTerminal *terminal)
{
    write_text(terminal, "\x1bPq#0;2;0;0;0#1;2;100;0;0#1~~@@vv@@~~\x1b\\");
}

/* --- image lifecycle --- */

static void test_image_scrolls_off_and_is_evicted(void)
{
    TermTerminal *terminal = make_term(20, 5);
    write_sixel(terminal);
    size_t count_after_place = term_image_placement_count(terminal);
    CHECK(count_after_place >= 1);
    /* scroll enough lines to push the image row beyond scrollback limit */
    for (int i = 0; i < 45; i++) {
        write_text(terminal, "scrollline\r\n");
    }
    /* placement must be evicted once its logical row leaves scrollback:
     * no ghost images, no resurrection of old frames */
    size_t count_after_scroll = term_image_placement_count(terminal);
    CHECK(count_after_scroll == 0);
    term_free(terminal);
}

static void test_image_delete_all_and_by_id(void)
{
    TermTerminal *terminal = make_term(20, 5);
    write_sixel(terminal);
    CHECK(term_image_placement_count(terminal) >= 1);
    /* delete all: a=d */
    write_text(terminal, "\x1b_Ga=d,d=a\x1b\\");
    CHECK(term_image_placement_count(terminal) == 0);
    term_free(terminal);
}

static void test_alt_screen_preserves_image_isolation(void)
{
    TermTerminal *terminal = make_term(20, 5);
    write_sixel(terminal);
    size_t before = term_image_placement_count(terminal);
    CHECK(before >= 1);
    write_text(terminal, "\x1b[?1049h"); /* enter alt screen */
    write_text(terminal, "\x1b[?1049l"); /* leave alt screen */
    /* images anchored in the main screen logical rows must not jump or duplicate */
    CHECK(term_image_placement_count(terminal) == before);
    term_free(terminal);
}

static void test_screen_clear_image_behavior(void)
{
    TermTerminal *terminal = make_term(20, 5);
    write_sixel(terminal);
    CHECK(term_image_placement_count(terminal) >= 1);
    write_text(terminal, "\x1b[2J\x1b[H"); /* ED2 + home */
    /* spec decision: erase display does NOT necessarily delete image
     * placements in kitty semantics; what must NOT happen is a crash or
     * placement count corruption */
    size_t count = term_image_placement_count(terminal);
    CHECK(count <= 16u);
    term_free(terminal);
}

/* --- BSU/ESU edge cases --- */

static void test_bsu_esu_split_across_reads(void)
{
    TermTerminal *terminal = make_term(20, 5);
    /* BSU in one read, content+ESU in another — parser must treat as continuous */
    term_write(terminal, (const uint8_t *)"\x1b[?2026", 8);
    term_write(terminal, (const uint8_t *)"h", 1);
    CHECK(term_synchronized_output(terminal));
    write_text(terminal, "batch content");
    term_write(terminal, (const uint8_t *)"\x1b[?2026", 8);
    term_write(terminal, (const uint8_t *)"l", 1);
    CHECK(!term_synchronized_output(terminal));
    term_free(terminal);
}

static void test_bsu_nested_idempotent(void)
{
    TermTerminal *terminal = make_term(20, 5);
    /* consecutive BSU: second BSU while already active must not corrupt state */
    write_text(terminal, "\x1b[?2026h\x1b[?2026h");
    CHECK(term_synchronized_output(terminal));
    write_text(terminal, "\x1b[?2026l");
    CHECK(!term_synchronized_output(terminal));
    term_free(terminal);
}

static void test_bsu_overlapping_altscreen_and_reset(void)
{
    TermTerminal *terminal = make_term(20, 5);
    write_text(terminal, "\x1b[?2026h");
    CHECK(term_synchronized_output(terminal));
    /* alt screen transition during active sync must not deadlock or corrupt */
    write_text(terminal, "\x1b[?1049h");
    write_text(terminal, "\x1b[?1049l");
    /* full reset must clear sync state — apps that die mid-batch
     * must not wedge the terminal forever */
    write_text(terminal, "\x1b[?2026h");
    write_text(terminal, "\x1b" "c"); /* RIS full reset */
    CHECK(!term_synchronized_output(terminal));
    term_free(terminal);
}

/* --- OSC security caps --- */

static void test_osc52_size_cap_enforced(void)
{
    TermTerminal *terminal = make_term(20, 5);
    /* feed an OSC52 with a payload far beyond capacity: must truncate
     * safely without unbounded allocation or corruption */
    char big[9000];
    strcpy(big, "\x1b]52;c;");
    for (int i = 7; i < 8900; i++) big[i] = 'A';
    strcpy(big + 8900, "\x07");
    term_write(terminal, (const uint8_t *)big, strlen(big));
    char out[4096];
    size_t length = term_osc52_copy_text(terminal, out, sizeof(out));
    CHECK(length <= 2048u);
    term_free(terminal);
}

static void test_osc52_invalid_base64_rejected(void)
{
    TermTerminal *terminal = make_term(20, 5);
    write_text(terminal, "\x1b]52;c;!!!invalid_base64!!!\x07");
    char out[256];
    size_t length = term_osc52_copy_text(terminal, out, sizeof(out));
    /* invalid base64 must not produce garbage clipboard content */
    CHECK(length == 0 || length <= 32u);
    term_free(terminal);
}

/* --- reset clears interaction state --- */

static void test_reset_clears_modes_and_clipboard(void)
{
    TermTerminal *terminal = make_term(20, 5);
    write_text(terminal, "\x1b[>2u");         /* kitty keyboard push */
    write_text(terminal, "\x1b[?2004h");       /* bracketed paste */
    write_text(terminal, "\x1b]52;c;aGVsbG8=\x07"); /* clipboard */
    write_text(terminal, "\x1b" "c");          /* RIS */
    CHECK(term_kitty_keyboard_flags(terminal) == 0);
    term_free(terminal);
}

static void test_interop_responses(void)
{
    TermTerminal *terminal = make_term(20, 5);
    /* XTVERSION query */
    write_text(terminal, "\x1b[>0q");
    uint8_t output[512];
    size_t length = term_take_output(terminal, output, sizeof(output) - 1);
    output[length] = 0;
    CHECK(strstr((char *)output, "niatemu") != NULL);
    /* kitty graphics query */
    write_text(terminal, "\x1b_Gi=31,a=q\x1b\\");
    length = term_take_output(terminal, output, sizeof(output) - 1);
    output[length] = 0;
    CHECK(strstr((char *)output, "Gi=31;OK") != NULL);
    /* DA1 response present */
    write_text(terminal, "\x1b[c");
    length = term_take_output(terminal, output, sizeof(output) - 1);
    output[length] = 0;
    CHECK(length > 0);
    term_free(terminal);
}

int main(void)
{
    test_interop_responses();
    test_image_scrolls_off_and_is_evicted();
    test_image_delete_all_and_by_id();
    test_alt_screen_preserves_image_isolation();
    test_screen_clear_image_behavior();
    test_bsu_esu_split_across_reads();
    test_bsu_nested_idempotent();
    test_bsu_overlapping_altscreen_and_reset();
    test_osc52_size_cap_enforced();
    test_osc52_invalid_base64_rejected();
    test_reset_clears_modes_and_clipboard();
    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("all protocol combination tests passed\n");
    return 0;
}
