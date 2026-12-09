#include "platform/split_layout.h"

#include <stddef.h>

static bool node_is_leaf(const SplitLayout *layout, int node)
{
    return node >= 0 && (unsigned)node < SPLIT_LAYOUT_MAX_NODES &&
           layout->nodes[node].active && layout->nodes[node].pane >= 0;
}

static int allocate_node(SplitLayout *layout)
{
    for (unsigned index = 0; index < SPLIT_LAYOUT_MAX_NODES; index++) {
        if (!layout->nodes[index].active) return (int)index;
    }
    return -1;
}

void split_layout_init(SplitLayout *layout, int initial_pane)
{
    for (unsigned index = 0; index < SPLIT_LAYOUT_MAX_NODES; index++) {
        layout->nodes[index] = (SplitLayoutNode){
            .active = false,
            .vertical = false,
            .parent = -1,
            .first = -1,
            .second = -1,
            .pane = -1,
        };
    }
    layout->nodes[0].active = true;
    layout->nodes[0].pane = initial_pane;
    layout->root = 0;
    layout->active_node = 0;
    layout->pane_count = 1;
    layout->zoomed_leaf = -1;
}

int split_layout_split(SplitLayout *layout, int leaf_node, int new_pane, bool vertical)
{
    if (!node_is_leaf(layout, leaf_node) || new_pane < 0 || layout->pane_count >= SPLIT_LAYOUT_MAX_PANES) return -1;
    int first = allocate_node(layout);
    if (first < 0) return -1;
    int old_pane = layout->nodes[leaf_node].pane;
    layout->nodes[first] = (SplitLayoutNode){
        .active = true,
        .vertical = false,
        .parent = leaf_node,
        .first = -1,
        .second = -1,
        .pane = old_pane,
    };
    int second = allocate_node(layout);
    if (second < 0) {
        layout->nodes[first].active = false;
        layout->nodes[first].pane = -1;
        return -1;
    }
    layout->nodes[second] = (SplitLayoutNode){
        .active = true,
        .vertical = false,
        .parent = leaf_node,
        .first = -1,
        .second = -1,
        .pane = new_pane,
    };
    layout->nodes[leaf_node].vertical = vertical;
    layout->nodes[leaf_node].first = first;
    layout->nodes[leaf_node].second = second;
    layout->nodes[leaf_node].pane = -1;
    layout->nodes[leaf_node].ratio = 50;
    layout->active_node = second;
    layout->pane_count++;
    return second;
}

bool split_layout_close(SplitLayout *layout, int leaf_node)
{
    if (layout->zoomed_leaf == leaf_node) layout->zoomed_leaf = -1;
    if (!node_is_leaf(layout, leaf_node) || layout->pane_count <= 1) return false;
    int parent = layout->nodes[leaf_node].parent;
    if (parent < 0) return false;
    int sibling = layout->nodes[parent].first == leaf_node
        ? layout->nodes[parent].second : layout->nodes[parent].first;
    int grandparent = layout->nodes[parent].parent;
    if (grandparent < 0) {
        layout->root = sibling;
    } else if (layout->nodes[grandparent].first == parent) {
        layout->nodes[grandparent].first = sibling;
    } else {
        layout->nodes[grandparent].second = sibling;
    }
    layout->nodes[sibling].parent = grandparent;
    layout->nodes[leaf_node].active = false;
    layout->nodes[leaf_node].pane = -1;
    layout->nodes[parent].active = false;
    layout->nodes[parent].first = -1;
    layout->nodes[parent].second = -1;
    layout->nodes[parent].pane = -1;
    layout->pane_count--;
    if (!split_layout_leaf_valid(layout, layout->active_node)) {
        while (!node_is_leaf(layout, sibling)) {
            sibling = layout->nodes[sibling].first;
        }
        layout->active_node = sibling;
    }
    return true;
}

bool split_layout_leaf_valid(const SplitLayout *layout, int node)
{
    return node_is_leaf(layout, node);
}

int split_layout_find_leaf(const SplitLayout *layout, int pane)
{
    for (unsigned index = 0; index < SPLIT_LAYOUT_MAX_NODES; index++) {
        if (layout->nodes[index].active && layout->nodes[index].pane == pane) return (int)index;
    }
    return -1;
}

static void layout_node_rects(const SplitLayout *layout, int node,
                              uint16_t column, uint16_t row, uint16_t columns, uint16_t rows,
                              SplitLayoutRect *rects, unsigned capacity, unsigned *count)
{
    if (node < 0 || *count >= capacity) return;
    const SplitLayoutNode *current = &layout->nodes[node];
    if (!current->active) return;
    if (current->pane >= 0) {
        rects[*count] = (SplitLayoutRect){
            .node = node,
            .pane = current->pane,
            .column = column,
            .row = row,
            .columns = columns,
            .rows = rows,
        };
        (*count)++;
        return;
    }
    if (current->vertical) {
        if (columns < 3) {
            layout_node_rects(layout, current->first, column, row, columns, rows, rects, capacity, count);
            return;
        }
        uint16_t left = (uint16_t)(((unsigned)(columns - 1u) * current->ratio) / 100u);
        if (left == 0) left = 1;
        uint16_t right = (uint16_t)(columns - 1u - left);
        layout_node_rects(layout, current->first, column, row, left, rows, rects, capacity, count);
        layout_node_rects(layout, current->second, (uint16_t)(column + left + 1u), row, right, rows, rects, capacity, count);
    } else {
        if (rows < 3) {
            layout_node_rects(layout, current->first, column, row, columns, rows, rects, capacity, count);
            return;
        }
        uint16_t top = (uint16_t)(((unsigned)(rows - 1u) * current->ratio) / 100u);
        if (top == 0) top = 1;
        uint16_t bottom = (uint16_t)(rows - 1u - top);
        layout_node_rects(layout, current->first, column, row, columns, top, rects, capacity, count);
        layout_node_rects(layout, current->second, column, (uint16_t)(row + top + 1u), columns, bottom, rects, capacity, count);
    }
}

unsigned split_layout_rects(const SplitLayout *layout, uint16_t columns, uint16_t rows,
                            SplitLayoutRect *rects, unsigned capacity)
{
    unsigned count = 0;
    if (layout->root >= 0 && columns != 0 && rows != 0) {
        if (capacity != 0 && split_layout_leaf_valid(layout, layout->zoomed_leaf)) {
            rects[0] = (SplitLayoutRect){
                .node = layout->zoomed_leaf,
                .pane = layout->nodes[layout->zoomed_leaf].pane,
                .column = 0,
                .row = 0,
                .columns = columns,
                .rows = rows,
            };
            return 1u;
        }
        layout_node_rects(layout, layout->root, 0, 0, columns, rows, rects, capacity, &count);
    }
    return count;
}

static int next_leaf_in_subtree(const SplitLayout *layout, int node, bool forward)
{
    while (node >= 0 && layout->nodes[node].active && layout->nodes[node].pane < 0) {
        node = forward ? layout->nodes[node].first : layout->nodes[node].second;
    }
    return node_is_leaf(layout, node) ? node : -1;
}

int split_layout_cycle_leaf(const SplitLayout *layout, int leaf_node, bool forward)
{
    if (!node_is_leaf(layout, leaf_node) || layout->pane_count <= 1) return leaf_node;
    int node = leaf_node;
    for (;;) {
        int parent = layout->nodes[node].parent;
        if (parent < 0) break;
        bool came_from_first = layout->nodes[parent].first == node;
        int sibling = came_from_first ? layout->nodes[parent].second : layout->nodes[parent].first;
        bool descend = forward ? came_from_first : !came_from_first;
        if (descend) {
            int candidate = next_leaf_in_subtree(layout, sibling, forward);
            if (candidate >= 0) return candidate;
        }
        node = parent;
    }
    int root = layout->root;
    while (root >= 0 && layout->nodes[root].active && layout->nodes[root].pane < 0) {
        root = forward ? layout->nodes[root].first : layout->nodes[root].second;
    }
    return node_is_leaf(layout, root) ? root : leaf_node;
}

static int edge_leaf_in_subtree(const SplitLayout *layout, int node, bool prefer_second)
{
    while (node >= 0 && layout->nodes[node].active && layout->nodes[node].pane < 0) {
        node = prefer_second ? layout->nodes[node].second : layout->nodes[node].first;
    }
    return node_is_leaf(layout, node) ? node : -1;
}

int split_layout_directional_leaf(const SplitLayout *layout, int leaf_node, int dx, int dy)
{
    if (!node_is_leaf(layout, leaf_node) || layout->pane_count <= 1) return leaf_node;
    int node = leaf_node;
    for (;;) {
        int parent = layout->nodes[node].parent;
        if (parent < 0) break;
        bool in_first = layout->nodes[parent].first == node;
        bool vertical = layout->nodes[parent].vertical;
        int target = -1;
        if (vertical && dx > 0 && in_first) {
            target = edge_leaf_in_subtree(layout, layout->nodes[parent].second, false);
        } else if (vertical && dx < 0 && !in_first) {
            target = edge_leaf_in_subtree(layout, layout->nodes[parent].first, true);
        } else if (!vertical && dy > 0 && in_first) {
            target = edge_leaf_in_subtree(layout, layout->nodes[parent].second, false);
        } else if (!vertical && dy < 0 && !in_first) {
            target = edge_leaf_in_subtree(layout, layout->nodes[parent].first, true);
        }
        if (target >= 0) return target;
        node = parent;
    }
    return leaf_node;
}

bool split_layout_adjust_ratio(SplitLayout *layout, int leaf_node, bool width, int delta)
{
    if (!node_is_leaf(layout, leaf_node) || layout->pane_count <= 1) return false;
    int node = leaf_node;
    for (;;) {
        int parent = layout->nodes[node].parent;
        if (parent < 0) return false;
        if (layout->nodes[parent].vertical == width) {
            bool in_first = layout->nodes[parent].first == node;
            int ratio = layout->nodes[parent].ratio;
            int adjustment = in_first ? delta : -delta;
            ratio += adjustment;
            if (ratio < 10) ratio = 10;
            if (ratio > 90) ratio = 90;
            if (ratio == layout->nodes[parent].ratio) return false;
            layout->nodes[parent].ratio = (uint8_t)ratio;
            return true;
        }
        node = parent;
    }
}

static int divider_hit_node(const SplitLayout *layout, int node,
                            uint16_t column, uint16_t row, uint16_t columns, uint16_t rows,
                            uint16_t hit_column, uint16_t hit_row)
{
    if (node < 0) return -1;
    const SplitLayoutNode *current = &layout->nodes[node];
    if (!current->active) return -1;
    if (current->pane >= 0) return -1;
    if (hit_column < column || hit_column >= (uint16_t)(column + columns) ||
        hit_row < row || hit_row >= (uint16_t)(row + rows)) return -1;
    if (current->vertical) {
        if (columns < 3) return divider_hit_node(layout, current->first, column, row, columns, rows, hit_column, hit_row);
        uint16_t left = (uint16_t)(((unsigned)(columns - 1u) * current->ratio) / 100u);
        if (left == 0) left = 1;
        uint16_t right = (uint16_t)(columns - 1u - left);
        if (hit_column == (uint16_t)(column + left)) return node;
        if (hit_column < (uint16_t)(column + left)) {
            return divider_hit_node(layout, current->first, column, row, left, rows, hit_column, hit_row);
        }
        return divider_hit_node(layout, current->second, (uint16_t)(column + left + 1u), row, right, rows, hit_column, hit_row);
    }
    if (rows < 3) return divider_hit_node(layout, current->first, column, row, columns, rows, hit_column, hit_row);
    uint16_t top = (uint16_t)(((unsigned)(rows - 1u) * current->ratio) / 100u);
    if (top == 0) top = 1;
    uint16_t bottom = (uint16_t)(rows - 1u - top);
    if (hit_row == (uint16_t)(row + top)) return node;
    if (hit_row < (uint16_t)(row + top)) {
        return divider_hit_node(layout, current->first, column, row, columns, top, hit_column, hit_row);
    }
    return divider_hit_node(layout, current->second, column, (uint16_t)(row + top + 1u), columns, bottom, hit_column, hit_row);
}

int split_layout_divider_hit(const SplitLayout *layout, uint16_t columns, uint16_t rows,
                             uint16_t column, uint16_t row)
{
    if (layout == NULL || layout->root < 0 || split_layout_leaf_valid(layout, layout->zoomed_leaf)) return -1;
    return divider_hit_node(layout, layout->root, 0, 0, columns, rows, column, row);
}

static bool node_region_recursive(const SplitLayout *layout, int node,
                                  uint16_t column, uint16_t row, uint16_t columns, uint16_t rows,
                                  int target, uint16_t *out_column, uint16_t *out_row,
                                  uint16_t *out_columns, uint16_t *out_rows)
{
    if (node < 0) return false;
    const SplitLayoutNode *current = &layout->nodes[node];
    if (!current->active) return false;
    if (node == target) {
        *out_column = column;
        *out_row = row;
        *out_columns = columns;
        *out_rows = rows;
        return true;
    }
    if (current->pane >= 0) return false;
    if (current->vertical) {
        if (columns < 3) return node_region_recursive(layout, current->first, column, row, columns, rows, target, out_column, out_row, out_columns, out_rows);
        uint16_t left = (uint16_t)(((unsigned)(columns - 1u) * current->ratio) / 100u);
        if (left == 0) left = 1;
        uint16_t right = (uint16_t)(columns - 1u - left);
        return node_region_recursive(layout, current->first, column, row, left, rows, target, out_column, out_row, out_columns, out_rows) ||
               node_region_recursive(layout, current->second, (uint16_t)(column + left + 1u), row, right, rows, target, out_column, out_row, out_columns, out_rows);
    }
    if (rows < 3) return node_region_recursive(layout, current->first, column, row, columns, rows, target, out_column, out_row, out_columns, out_rows);
    uint16_t top = (uint16_t)(((unsigned)(rows - 1u) * current->ratio) / 100u);
    if (top == 0) top = 1;
    uint16_t bottom = (uint16_t)(rows - 1u - top);
    return node_region_recursive(layout, current->first, column, row, columns, top, target, out_column, out_row, out_columns, out_rows) ||
           node_region_recursive(layout, current->second, column, (uint16_t)(row + top + 1u), columns, bottom, target, out_column, out_row, out_columns, out_rows);
}

bool split_layout_node_region(const SplitLayout *layout, int node, uint16_t columns, uint16_t rows,
                              uint16_t *column, uint16_t *row, uint16_t *out_columns, uint16_t *out_rows)
{
    if (layout == NULL || node < 0) return false;
    return node_region_recursive(layout, layout->root, 0, 0, columns, rows, node, column, row, out_columns, out_rows);
}

bool split_layout_set_ratio(SplitLayout *layout, int node, uint8_t ratio)
{
    if (layout == NULL || node < 0 || (unsigned)node >= SPLIT_LAYOUT_MAX_NODES) return false;
    if (!layout->nodes[node].active || layout->nodes[node].pane >= 0) return false;
    if (ratio < 10u) ratio = 10u;
    if (ratio > 90u) ratio = 90u;
    if (layout->nodes[node].ratio == ratio) return false;
    layout->nodes[node].ratio = ratio;
    return true;
}
