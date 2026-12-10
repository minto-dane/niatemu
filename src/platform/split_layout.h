#ifndef NIATEMU_PLATFORM_SPLIT_LAYOUT_H
#define NIATEMU_PLATFORM_SPLIT_LAYOUT_H

#include <stdbool.h>
#include <stdint.h>

#define SPLIT_LAYOUT_MAX_NODES 15u
#define SPLIT_LAYOUT_MAX_PANES 8u

typedef struct SplitLayoutNode {
    bool active;
    bool vertical;
    int parent;
    int first;
    int second;
    int pane;
    uint8_t ratio;
} SplitLayoutNode;

typedef struct SplitLayout {
    SplitLayoutNode nodes[SPLIT_LAYOUT_MAX_NODES];
    int root;
    int active_node;
    unsigned pane_count;
    int zoomed_leaf;
} SplitLayout;

typedef struct SplitLayoutRect {
    int node;
    int pane;
    uint16_t column;
    uint16_t row;
    uint16_t columns;
    uint16_t rows;
} SplitLayoutRect;

void split_layout_init(SplitLayout *layout, int initial_pane);
int split_layout_split(SplitLayout *layout, int leaf_node, int new_pane, bool vertical);
bool split_layout_close(SplitLayout *layout, int leaf_node);
unsigned split_layout_rects(const SplitLayout *layout, uint16_t columns, uint16_t rows,
                            SplitLayoutRect *rects, unsigned capacity);
int split_layout_cycle_leaf(const SplitLayout *layout, int leaf_node, bool forward);
bool split_layout_leaf_valid(const SplitLayout *layout, int node);
int split_layout_find_leaf(const SplitLayout *layout, int pane);
int split_layout_directional_leaf(const SplitLayout *layout, int leaf_node, int dx, int dy);
bool split_layout_adjust_ratio(SplitLayout *layout, int leaf_node, bool width, int delta);
int split_layout_divider_hit(const SplitLayout *layout, uint16_t columns, uint16_t rows,
                             uint16_t column, uint16_t row);
bool split_layout_node_region(const SplitLayout *layout, int node, uint16_t columns, uint16_t rows,
                              uint16_t *column, uint16_t *row, uint16_t *out_columns, uint16_t *out_rows);
bool split_layout_set_ratio(SplitLayout *layout, int node, uint8_t ratio);

#endif
