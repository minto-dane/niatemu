#define _GNU_SOURCE
#include "isolation/iso_client.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

/* exercises iso_view_refresh against a hand-built segment acting as the
   parser process: full first frame, damage-range-only updates, grapheme
   offset shifts, empty damage, a torn (mid-publish) read, an insane
   damage range falling back to the full path, and a geometry change.
   the segment layout arithmetic mirrors iso_client.c's static helper */

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wcast-align"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-align"
#endif
typedef struct TestSegment {
    uint8_t *base;
    IsoHeader *header;
    IsoCell *cells;      /* visible region, ISO_LAYOUT_COLUMNS stride */
    char *strings;       /* string region */
} TestSegment;
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        return 1; \
    } \
} while (0)

static size_t test_segment_size(void)
{
    return sizeof(IsoHeader) +
           (size_t)ISO_LAYOUT_COLUMNS * ISO_LAYOUT_ROWS * sizeof(IsoCell) +
           (size_t)ISO_SCROLLBACK_ROWS * ISO_LAYOUT_COLUMNS * sizeof(IsoCell) +
           ISO_STRING_REGION_BYTES + ISO_PLACEMENTS_BYTES + 4096u;
}

static void seg_zero_cell(TestSegment *seg, uint16_t row, uint16_t column)
{
    memset(&seg->cells[(size_t)row * ISO_LAYOUT_COLUMNS + column], 0, sizeof(IsoCell));
}

static void seg_set_cell(TestSegment *seg, uint16_t row, uint16_t column, uint32_t scalar,
                         uint32_t foreground, uint32_t grapheme_off)
{
    IsoCell *cell = &seg->cells[(size_t)row * ISO_LAYOUT_COLUMNS + column];
    memset(cell, 0, sizeof(*cell));
    cell->scalar = scalar;
    cell->width = 1;
    cell->foreground = foreground;
    cell->background = 0x222222u;
    cell->attrs = 0;
    cell->grapheme_off = grapheme_off;
}

/* intern bytes at the current used offset (region rewritten per frame,
   offset 0 is the absent sentinel so interning starts at 1) */
static uint32_t seg_intern(TestSegment *seg, const char *bytes, size_t length)
{
    uint32_t offset = seg->header->string_region_used;
    memcpy(seg->strings + offset, bytes, length);
    seg->strings[offset + length] = '\0';
    seg->header->string_region_used = offset + (uint32_t)length + 1u;
    return offset;
}

static void publish_begin(TestSegment *seg, uint32_t counter, uint32_t damage_lo, uint32_t damage_hi)
{
    seg->header->seqlock_lo++;
    __sync_synchronize();
    seg->header->frame_counter = counter;
    seg->header->damage_row_lo = damage_lo;
    seg->header->damage_row_hi = damage_hi;
    seg->header->string_region_used = 1;
}

static void publish_end(TestSegment *seg)
{
    __sync_synchronize();
    seg->header->seqlock_hi++;
}

static const TermCell *shadow_at(IsoViewState *view, uint16_t row, uint16_t column)
{
    return iso_view_cell_at(view, row, column, 0);
}

int main(void)
{
    TestSegment seg;
    memset(&seg, 0, sizeof(seg));
    int shm_fd = memfd_create("niatemu-iso-test", 0);
    CHECK(shm_fd >= 0);
    size_t segment_size = test_segment_size();
    CHECK(ftruncate(shm_fd, (off_t)segment_size) == 0);
    void *mapping = mmap(NULL, segment_size, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
    CHECK(mapping != MAP_FAILED);
    seg.base = (uint8_t *)mapping;
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wcast-align"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-align"
#endif
    seg.header = (IsoHeader *)(void *)seg.base;
    seg.cells = (IsoCell *)(void *)(seg.base + ISO_VISIBLE_OFF);
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
    seg.strings = (char *)(seg.base + ISO_STRINGS_OFF);
    seg.header->magic = ISO_MAGIC;
    seg.header->version = ISO_VERSION;
    seg.header->columns = 4;
    seg.header->rows = 3;
    seg.header->cell_region_off = ISO_VISIBLE_OFF;
    seg.header->string_region_off = ISO_STRINGS_OFF;
    seg.header->string_region_used = 1;

    IsoClient client;
    memset(&client, 0, sizeof(client));
    CHECK(iso_client_adopt(&client, -1, shm_fd, -1, 4, 3));
    IsoViewState view;
    memset(&view, 0, sizeof(view));
    CHECK(iso_view_init(&view, &client, 4, 3));

    /* frame 1: first publish takes the full path whatever damage says.
       row0: 'A', composed 'e' (e + combining acute U+0301); row1: 'B','C' */
    publish_begin(&seg, 1, 0, 3);
    uint32_t grapheme_off = seg_intern(&seg, "e\xcc\x81", 3);
    seg_set_cell(&seg, 0, 0, 'A', 0x111111u, 0);
    seg_set_cell(&seg, 0, 1, 'e', 0x111111u, grapheme_off);
    seg_set_cell(&seg, 1, 0, 'B', 0x222222u, 0);
    seg_set_cell(&seg, 1, 1, 'C', 0x222222u, 0);
    publish_end(&seg);
    CHECK(iso_view_refresh(&view));
    CHECK(shadow_at(&view, 0, 0) != NULL && shadow_at(&view, 0, 0)->scalar == 'A');
    CHECK(shadow_at(&view, 0, 0)->foreground == 0x111111u);
    {
        uint32_t scalars[4] = {0, 0, 0, 0};
        size_t count = iso_view_grapheme(&view, shadow_at(&view, 0, 1), scalars, 4);
        CHECK(count == 2 && scalars[0] == 'e' && scalars[1] == 0x301u);
    }
    CHECK(shadow_at(&view, 1, 1)->scalar == 'C');

    /* frame 2: damage is row 1 only; 'B' becomes 'Z'. the grapheme in
       row 0 is re-interned at the same offset and must survive intact */
    publish_begin(&seg, 2, 1, 2);
    grapheme_off = seg_intern(&seg, "e\xcc\x81", 3);
    seg_set_cell(&seg, 0, 1, 'e', 0x111111u, grapheme_off);
    seg_set_cell(&seg, 1, 0, 'Z', 0x333333u, 0);
    publish_end(&seg);
    CHECK(iso_view_refresh(&view));
    CHECK(shadow_at(&view, 1, 0)->scalar == 'Z');
    CHECK(shadow_at(&view, 1, 0)->foreground == 0x333333u);
    CHECK(shadow_at(&view, 0, 0)->scalar == 'A');
    {
        uint32_t scalars[4] = {0, 0, 0, 0};
        size_t count = iso_view_grapheme(&view, shadow_at(&view, 0, 1), scalars, 4);
        CHECK(count == 2 && scalars[0] == 'e' && scalars[1] == 0x301u);
    }

    /* frames 3+4, skipped: two publishes with no refresh in between.
       frame 4's damage range covers only its own row — the row frame 3
       changed would be lost forever if the differential path trusted a
       range whose frame is not exactly the next one. the refresh after
       the skip must land BOTH changes (full-path fallback) */
    publish_begin(&seg, 3, 2, 3);
    grapheme_off = seg_intern(&seg, "e\xcc\x81", 3);
    seg_set_cell(&seg, 0, 1, 'e', 0x111111u, grapheme_off);
    seg_set_cell(&seg, 2, 0, 'R', 0x777777u, 0);
    publish_end(&seg);
    publish_begin(&seg, 4, 0, 1);
    grapheme_off = seg_intern(&seg, "e\xcc\x81", 3);
    seg_set_cell(&seg, 0, 0, 'S', 0x111111u, 0);
    seg_set_cell(&seg, 0, 1, 'e', 0x111111u, grapheme_off);
    seg_set_cell(&seg, 2, 0, 'R', 0x777777u, 0);
    publish_end(&seg);
    CHECK(iso_view_refresh(&view));
    CHECK(shadow_at(&view, 2, 0)->scalar == 'R');
    CHECK(shadow_at(&view, 0, 0)->scalar == 'S');
    CHECK(shadow_at(&view, 1, 0)->scalar == 'Z');
    {
        uint32_t scalars[4] = {0, 0, 0, 0};
        size_t count = iso_view_grapheme(&view, shadow_at(&view, 0, 1), scalars, 4);
        CHECK(count == 2 && scalars[0] == 'e' && scalars[1] == 0x301u);
    }

    /* frame 5: damage row 0 only, and the grapheme string moved (padding
       interned first shifts its offset). the cell's wire bytes differ in
       grapheme_off, so it must reconvert and resolve at the new offset */
    publish_begin(&seg, 5, 0, 1);
    (void)seg_intern(&seg, "xx", 2);
    grapheme_off = seg_intern(&seg, "e\xcc\x81", 3);
    CHECK(grapheme_off != 1u);
    seg_set_cell(&seg, 0, 1, 'e', 0x111111u, grapheme_off);
    publish_end(&seg);
    CHECK(iso_view_refresh(&view));
    {
        uint32_t scalars[4] = {0, 0, 0, 0};
        size_t count = iso_view_grapheme(&view, shadow_at(&view, 0, 1), scalars, 4);
        CHECK(count == 2 && scalars[0] == 'e' && scalars[1] == 0x301u);
    }
    CHECK(shadow_at(&view, 1, 0)->scalar == 'Z');

    /* frame 6: published with an empty damage range (colour-only style
       frame): refresh succeeds and the shadow is untouched */
    publish_begin(&seg, 6, 0, 0);
    (void)seg_intern(&seg, "xx", 2);
    grapheme_off = seg_intern(&seg, "e\xcc\x81", 3);
    seg_set_cell(&seg, 0, 1, 'e', 0x111111u, grapheme_off);
    publish_end(&seg);
    CHECK(iso_view_refresh(&view));
    CHECK(shadow_at(&view, 1, 0)->scalar == 'Z');

    /* frame 7, torn: writer bumped the counter and mutated a cell but
       has not closed the seqlock. refresh must refuse and keep showing
       the previous consistent frame; completing the publish then works */
    publish_begin(&seg, 7, 1, 2);
    (void)seg_intern(&seg, "xx", 2);
    grapheme_off = seg_intern(&seg, "e\xcc\x81", 3);
    seg_set_cell(&seg, 0, 1, 'e', 0x111111u, grapheme_off);
    seg_set_cell(&seg, 1, 1, 'T', 0x444444u, 0);
    CHECK(!iso_view_refresh(&view));
    CHECK(shadow_at(&view, 1, 1)->scalar == 'C');
    publish_end(&seg);
    CHECK(iso_view_refresh(&view));
    CHECK(shadow_at(&view, 1, 1)->scalar == 'T');

    /* frame 8: insane damage range (hi beyond rows) degrades to the
       full path instead of being trusted — the change still lands */
    publish_begin(&seg, 8, 2, 99);
    (void)seg_intern(&seg, "xx", 2);
    grapheme_off = seg_intern(&seg, "e\xcc\x81", 3);
    seg_set_cell(&seg, 0, 1, 'e', 0x111111u, grapheme_off);
    seg_set_cell(&seg, 2, 3, 'Q', 0x555555u, 0);
    publish_end(&seg);
    CHECK(iso_view_refresh(&view));
    CHECK(shadow_at(&view, 2, 3)->scalar == 'Q');
    CHECK(shadow_at(&view, 1, 0)->scalar == 'Z');

    /* frame 9: geometry change (4x3 -> 3x2) reallocates the shadow
       family and reconverts fully under the new shape. the per-cell
       refresh path must refuse the resize: renderers hold cell pointers
       into the current shadow across cell_at calls, and reallocating under
       them is the use-after-free ASan caught during font zoom. the shadow
       pointer, geometry and contents stay intact until a full refresh runs
       at the next frame boundary */
    const TermCell *cell_before = shadow_at(&view, 0, 0);
    CHECK(cell_before != NULL && cell_before->scalar == 'S');
    publish_begin(&seg, 9, 0, 2);
    grapheme_off = seg_intern(&seg, "e\xcc\x81", 3);
    seg.header->columns = 3;
    seg.header->rows = 2;
    seg_set_cell(&seg, 0, 0, 'N', 0x666666u, 0);
    seg_set_cell(&seg, 0, 1, 'e', 0x666666u, grapheme_off);
    seg_set_cell(&seg, 1, 0, 'M', 0x666666u, 0);
    seg_zero_cell(&seg, 1, 1);
    seg_zero_cell(&seg, 1, 2);
    publish_end(&seg);
    CHECK(!iso_view_refresh_cell(&view));
    CHECK(shadow_at(&view, 0, 0) == cell_before);
    CHECK(cell_before->scalar == 'S');
    CHECK(view.columns == 4 && view.rows == 3);
    CHECK(iso_view_refresh(&view));
    CHECK(view.columns == 3 && view.rows == 2);
    CHECK(shadow_at(&view, 0, 0)->scalar == 'N');
    CHECK(shadow_at(&view, 1, 0)->scalar == 'M');
    CHECK(shadow_at(&view, 0, 2)->scalar == 0);
    {
        uint32_t scalars[4] = {0, 0, 0, 0};
        size_t count = iso_view_grapheme(&view, shadow_at(&view, 0, 1), scalars, 4);
        CHECK(count == 2 && scalars[0] == 'e' && scalars[1] == 0x301u);
    }

    /* idle gate: no new publish, refresh is a cheap success */
    CHECK(iso_view_refresh(&view));
    CHECK(shadow_at(&view, 0, 0)->scalar == 'N');

    /* The same area with a different pitch is still a geometry change.
       A partial conversion here would leave the last two rows stale. */
    publish_begin(&seg, 10, 0, 1);
    seg.header->columns = 2;
    seg.header->rows = 3;
    seg_set_cell(&seg, 2, 1, 'X', 0x123456u, 0);
    publish_end(&seg);
    CHECK(!iso_view_refresh_cell(&view));
    CHECK(view.columns == 3 && view.rows == 2);
    CHECK(iso_view_refresh(&view));
    CHECK(view.columns == 2 && view.rows == 3);
    CHECK(shadow_at(&view, 2, 1)->scalar == 'X');
    publish_begin(&seg, 11, 0, 0);
    seg.header->columns = ISO_LAYOUT_COLUMNS + 1u;
    publish_end(&seg);
    CHECK(!iso_view_refresh(&view));
    CHECK(shadow_at(&view, 2, 1)->scalar == 'X');

    iso_view_destroy(&view);
    iso_client_destroy(&client); /* also closes the adopted shm fd */
    munmap(mapping, segment_size);
    puts("iso view damage tests passed");
    return 0;
}
