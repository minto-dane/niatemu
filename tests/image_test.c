#include "core/term.h"

#include <stdio.h>
#include <stdlib.h>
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

    /* chunked transmission reassembles payload across continuation commands */
    feed(terminal, "\x1b_Ga=T,t=d,q=2,m=1;AAAACHUNK1\x1b\\");
    CHECK((term_take_events(terminal) & TERM_EVENT_IMAGE) == 0);
    CHECK(term_image_placement_count(terminal) == 0);
    feed(terminal, "\x1b_Gm=1;CHUNK2\x1b\\");
    CHECK((term_take_events(terminal) & TERM_EVENT_IMAGE) == 0);
    feed(terminal, "\x1b_Gm=0;CHUNK3\x1b\\");
    CHECK((term_take_events(terminal) & TERM_EVENT_IMAGE) != 0);
    CHECK(term_image_placement_count(terminal) == 1);
    char big_payload[64];
    size_t copied = term_image_copy_payload(terminal, big_payload, sizeof(big_payload));
    CHECK(copied == strlen("AAAACHUNK1CHUNK2CHUNK3"));
    CHECK(memcmp(big_payload, "AAAACHUNK1CHUNK2CHUNK3", copied) == 0);
    CHECK(term_image_payload_length(terminal) == copied);
    term_image_payload_release(terminal);
    CHECK(term_image_payload_length(terminal) == 0);
    CHECK(term_image_placement_count(terminal) == 1);
    /* Cross two growth boundaries, then complete with an empty chunk. */
    char chunk[3001];
    memset(chunk, 'A', sizeof(chunk) - 1u);
    chunk[sizeof(chunk) - 1u] = '\0';
    for (int part = 0; part < 3; part++) {
        feed(terminal, part == 0 ? "\x1b_Ga=T,m=1;" : "\x1b_Gm=1;");
        feed(terminal, chunk);
        feed(terminal, "\x1b\\");
        CHECK((term_take_events(terminal) & TERM_EVENT_IMAGE) == 0);
    }
    feed(terminal, "\x1b_Gm=0;\x1b\\");
    CHECK((term_take_events(terminal) & TERM_EVENT_IMAGE) != 0);
    CHECK(term_image_payload_length(terminal) == 9000u);
    char joined[9001];
    CHECK(term_image_copy_payload(terminal, joined, sizeof(joined)) == 9000u);
    CHECK(strspn(joined, "A") == 9000u);
    term_image_payload_release(terminal);
    (void)term_take_events(terminal);
    for (int line = 0; line < 30; line++) {
        feed(terminal, "line\r\n");
    }
    (void)term_take_events(terminal);
    CHECK(term_image_placement_count(terminal) == 0);

    /* deletion commands remove placements */
    feed(terminal, "\x1b_Ga=T,t=d,q=2,i=7;AAAA\x1b\\");
    CHECK(term_image_is_placed(terminal, 7u));
    (void)term_take_events(terminal);
    CHECK(term_image_placement_count(terminal) == 1);
    feed(terminal, "\x1b_Ga=d,d=i,i=7;\x1b\\");
    CHECK(!term_image_is_placed(terminal, 7u));
    CHECK(term_image_payload_length(terminal) == 0u);
    (void)term_take_events(terminal);
    CHECK(term_image_placement_count(terminal) == 0);
    feed(terminal, "\x1b_Ga=T,t=d,q=2,i=8;AAAA\x1b\\");
    feed(terminal, "\x1b_Ga=T,t=d,q=2,i=9;AAAA\x1b\\");
    (void)term_take_events(terminal);
    CHECK(term_image_placement_count(terminal) == 2);
    feed(terminal, "\x1b_Ga=d,d=a;\x1b\\");
    (void)term_take_events(terminal);
    CHECK(term_image_placement_count(terminal) == 0);

    /* sixel DCS streams decode into placements with direct rgba */
    feed(terminal, "\x1bPq#1;2;100;0;0#1!4~\x1b\\");
    CHECK((term_take_events(terminal) & TERM_EVENT_IMAGE) != 0);
    CHECK(term_image_placement_count(terminal) == 1);
    CHECK(term_image_event_sixel(terminal));
    int sixel_width = 0;
    int sixel_height = 0;
    uint8_t *rgba = term_sixel_take_rgba(terminal, &sixel_width, &sixel_height);
    CHECK(rgba != NULL);
    CHECK(sixel_width == 4);
    CHECK(sixel_height == 6);
    CHECK(rgba[2] == 255u && rgba[3] == 255u);
    free(rgba);
    CHECK(term_sixel_take_rgba(terminal, &sixel_width, &sixel_height) == NULL);

    /* aborted sixel produces nothing */
    feed(terminal, "\x1bPq#1;2;100;0;0#1!4");
    feed(terminal, "\x18");
    CHECK((term_take_events(terminal) & TERM_EVENT_IMAGE) == 0);
    CHECK(term_image_placement_count(terminal) == 1);

    feed(terminal, "\x1b_Ga=d,d=a;\x1b\\");
    (void)term_take_events(terminal);
    CHECK(term_image_placement_count(terminal) == 0);

    /* iterm2 OSC 1337 inline images create direct png placements */
    feed(terminal, "\x1b]1337;File=inline=1:QUJD\x07");
    CHECK((term_take_events(terminal) & TERM_EVENT_IMAGE) != 0);
    CHECK(term_image_placement_count(terminal) == 1);
    CHECK(!term_image_event_sixel(terminal));
    CHECK(term_image_event_direct(terminal));
    CHECK(term_image_payload_length(terminal) == 4u);
    feed(terminal, "\x1b_Ga=d,d=a;\x1b\\");
    (void)term_take_events(terminal);
    CHECK(term_image_placement_count(terminal) == 0);

    /* Only the initial chunk carries metadata. Deleting its id, cancelling
       a continuation or starting another image must release partial data. */
    feed(terminal, "\x1b_Ga=T,t=f,i=17,c=3,r=2,m=1;A\x1b\\\x1b_Gm=0;B\x1b\\");
    CHECK(term_image_placement_at(terminal, 0, &info));
    CHECK(info.image_id == 17u && info.rows_span == 2u && info.cols_span == 3u);
    CHECK(!term_image_event_direct(terminal));
    feed(terminal, "\x1b_Ga=d,d=a;\x1b\\");
    feed(terminal, "\x1b_Ga=T,i=8,m=1;part\x1b\\\x1b_Ga=d,d=i,i=8;\x1b\\\x1b_Gm=0;end\x1b\\");
    CHECK(term_image_placement_count(terminal) == 0);
    feed(terminal, "\x1b_Ga=T,m=1;part\x1b\\\x1b_Gm=1;more\x18\x1b_Gm=0;end\x1b\\");
    CHECK(term_image_placement_count(terminal) == 0);
    feed(terminal, "\x1b_Ga=T,m=1;part\x1b\\\x1b_Ga=T,i=3;new\x1b\\");
    CHECK(term_image_payload_length(terminal) == 3u);
    CHECK(term_image_is_placed(terminal, 3u));
    feed(terminal, "\x1b_Ga=d,d=a;\x1b\\");

    /* malformed and unsupported commands are ignored */
    feed(terminal, "\x1b_Ga=T,m=1;partial\x1b\\\x1b_Ga=d,d=a;\x1b\\");
    (void)term_take_events(terminal);
    feed(terminal, "\x1b_Gm=0;old\x1b\\");
    feed(terminal, "\x1b_Ga=X,t=d;AAAA\x1b\\");
    feed(terminal, "\x1b_Xnotimage\x1b\\");
    feed(terminal, "\x1b_Gtruncated");
    CHECK((term_take_events(terminal) & TERM_EVENT_IMAGE) == 0);
    CHECK(term_image_placement_count(terminal) == 0);

    term_free(terminal);
    printf("image placement tests passed\n");
    return 0;
}
