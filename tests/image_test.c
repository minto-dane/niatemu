#include "core/term.h"

#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "CHECK failed at line %d: %s\n", __LINE__, #condition); \
        return 1; \
    } \
} while (0)

static TermTerminal *create_terminal(void)
{
    TermConfig config = {
        .columns = 20, .rows = 4, .max_columns = 40, .max_rows = 10, .scrollback_lines = 8,
    };
    return term_new(&config, NULL);
}

static void feed(TermTerminal *terminal, const char *text)
{
    term_write(terminal, (const uint8_t *)text, strlen(text));
}

int main(void)
{
    TermTerminal *terminal = create_terminal();
    CHECK(terminal != NULL);
    CHECK(term_image_placement_count(terminal) == 0);

    feed(terminal, "\x1b_Ga=T,t=d,q=2;AAAA\x1b\\");
    CHECK((term_take_events(terminal) & TERM_EVENT_IMAGE) != 0);
    CHECK(term_image_placement_count(terminal) == 1);
    TermImagePlacementInfo info;
    CHECK(term_image_placement_at(terminal, 0, &info));
    CHECK(info.logical_row == 0);
    CHECK(info.span_pending);
    CHECK(info.image_id == 1u);
    char payload[16];
    CHECK(term_image_copy_payload(terminal, payload, sizeof(payload)) == 4u);
    CHECK(strcmp(payload, "AAAA") == 0);
    CHECK(term_image_event_direct(terminal));

    CHECK(term_image_set_span(terminal, 1u, 3u, 7u));
    CHECK(term_image_placement_at(terminal, 0, &info));
    CHECK(info.rows_span == 3u && info.cols_span == 7u && !info.span_pending);

    feed(terminal, "\x1b_Ga=T,t=f,q=2,i=42;BBBB\x1b\\");
    (void)term_take_events(terminal);
    CHECK(term_image_placement_count(terminal) == 2);
    CHECK(term_image_placement_at(terminal, 1, &info));
    CHECK(info.image_id == 42u);
    CHECK(!term_image_event_direct(terminal));

    /* scrollback eviction removes placements whose rows fall out */
    for (int line = 0; line < 30; line++) {
        feed(terminal, "line\r\n");
    }
    (void)term_take_events(terminal);
    CHECK(term_image_placement_count(terminal) == 0);

    /* malformed and unsupported commands are ignored */
    feed(terminal, "\x1b_Ga=X,t=d;AAAA\x1b\\");
    feed(terminal, "\x1b_Xnotimage\x1b\\");
    feed(terminal, "\x1b_Gtruncated");
    CHECK((term_take_events(terminal) & TERM_EVENT_IMAGE) == 0);
    CHECK(term_image_placement_count(terminal) == 0);

    term_free(terminal);
    printf("image placement tests passed\n");
    return 0;
}
