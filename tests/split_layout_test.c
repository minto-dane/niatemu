#include "platform/split_layout.h"

#include <stdio.h>

#define CHECK(condition) do { if (!(condition)) { fprintf(stderr, "check failed %s:%d: %s\n", __FILE__, __LINE__, #condition); return 1; } } while (0)

int main(void)
{
    SplitLayout layout;
    split_layout_init(&layout, 10);
    CHECK(layout.root == 0 && layout.pane_count == 1 && layout.active_node == 0);
    int right = split_layout_split(&layout, 0, 11, true);
    CHECK(right > 0 && layout.pane_count == 2 && split_layout_leaf_valid(&layout, right));
    int bottom = split_layout_split(&layout, right, 12, false);
    CHECK(bottom > 0 && layout.pane_count == 3);
    SplitLayoutRect rects[SPLIT_LAYOUT_MAX_PANES];
    unsigned count = split_layout_rects(&layout, 81, 25, rects, SPLIT_LAYOUT_MAX_PANES);
    CHECK(count == 3);
    CHECK(rects[0].pane == 10 && rects[0].column == 0 && rects[0].columns == 40 && rects[0].rows == 25);
    CHECK(rects[1].pane == 11 && rects[1].column == 41 && rects[1].columns == 40 && rects[1].rows == 12);
    CHECK(rects[2].pane == 12 && rects[2].column == 41 && rects[2].columns == 40 && rects[2].row == 13 && rects[2].rows == 12);
    int cycle = split_layout_cycle_leaf(&layout, split_layout_find_leaf(&layout, 10), true);
    CHECK(split_layout_leaf_valid(&layout, cycle));
    CHECK(split_layout_close(&layout, bottom));
    CHECK(layout.pane_count == 2);
    int reused = split_layout_split(&layout, split_layout_find_leaf(&layout, 11), 13, false);
    CHECK(reused >= 0 && layout.pane_count == 3);
    while (layout.pane_count > 1) {
        CHECK(split_layout_close(&layout, layout.active_node));
    }
    CHECK(layout.pane_count == 1);
    return 0;
}
