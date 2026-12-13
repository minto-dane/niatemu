#define _POSIX_C_SOURCE 200809L

#include "platform/workspace.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void workspace_snapshot_init(WorkspaceSnapshot *snapshot)
{
    memset(snapshot, 0, sizeof(*snapshot));
    for (unsigned index = 0; index < WORKSPACE_MAX_TABS; index++) {
        snapshot->tabs[index].root = -1;
        snapshot->tabs[index].active_node = -1;
    }
}

static bool parse_unsigned_text(const char *text, unsigned maximum, unsigned *out)
{
    if (*text == '\0') return false;
    unsigned value = 0;
    for (const char *p = text; *p != '\0'; p++) {
        if (*p < '0' || *p > '9') return false;
        unsigned digit = (unsigned)(*p - '0');
        /* digit must not exceed maximum or the subtraction below underflows
           and the overflow guard passes everything (e.g. maximum 7 accepted
           "8", "9", "99" — out-of-range tab slots) */
        if (digit > maximum) return false;
        if (value > (maximum - digit) / 10u) return false;
        value = value * 10u + digit;
    }
    *out = value;
    return true;
}

static bool parse_int_text(const char *text, int *out)
{
    if (*text == '\0') return false;
    bool negative = false;
    const char *p = text;
    if (*p == '-') {
        negative = true;
        p++;
    }
    if (*p == '\0') return false;
    unsigned value = 0;
    for (; *p != '\0'; p++) {
        if (*p < '0' || *p > '9') return false;
        unsigned digit = (unsigned)(*p - '0');
        if (value > (1000u - digit) / 10u) return false;
        value = value * 10u + digit;
    }
    *out = negative ? -(int)value : (int)value;
    return true;
}

static void copy_bounded(char *destination, size_t capacity, const char *source, size_t length)
{
    if (length >= capacity) length = capacity - 1u;
    memcpy(destination, source, length);
    destination[length] = '\0';
}

static bool hex_value(uint8_t byte, uint8_t *value)
{
    if (byte >= '0' && byte <= '9') *value = (uint8_t)(byte - '0');
    else if (byte >= 'a' && byte <= 'f') *value = (uint8_t)(byte - 'a' + 10);
    else if (byte >= 'A' && byte <= 'F') *value = (uint8_t)(byte - 'A' + 10);
    else return false;
    return true;
}

static bool parse_hex_bytes(const char *text, size_t length, uint8_t *destination,
                            size_t capacity, size_t *out_length)
{
    if ((length & 1u) != 0 || length / 2u > capacity) return false;
    for (size_t index = 0; index < length / 2u; index++) {
        uint8_t high, low;
        if (!hex_value((uint8_t)text[index * 2u], &high) ||
            !hex_value((uint8_t)text[index * 2u + 1u], &low)) return false;
        destination[index] = (uint8_t)((high << 4) | low);
    }
    *out_length = length / 2u;
    return true;
}

static size_t split_fields(const char *line, size_t length, char separator,
                           const char **fields, size_t *field_lengths, size_t capacity)
{
    size_t count = 0;
    size_t start = 0;
    for (size_t index = 0; index <= length; index++) {
        if (index == length || line[index] == separator) {
            if (count >= capacity) return count;
            fields[count] = line + start;
            field_lengths[count] = index - start;
            count++;
            start = index + 1u;
        }
    }
    return count;
}

static bool field_text(const char *field, size_t length, char *out, size_t capacity)
{
    if (length == 0 || length >= capacity) return false;
    copy_bounded(out, capacity, field, length);
    return true;
}

static bool field_unsigned(const char *field, size_t length, unsigned maximum, unsigned *out)
{
    char text[16];
    if (length == 0 || length >= sizeof(text)) return false;
    copy_bounded(text, sizeof(text), field, length);
    return parse_unsigned_text(text, maximum, out);
}

static bool field_int(const char *field, size_t length, int *out)
{
    char text[16];
    if (length == 0 || length >= sizeof(text)) return false;
    copy_bounded(text, sizeof(text), field, length);
    return parse_int_text(text, out);
}

bool workspace_snapshot_parse(WorkspaceSnapshot *snapshot, const char *bytes, size_t length)
{
    workspace_snapshot_init(snapshot);
    const char header[] = "niatemu-session-v2\n";
    if (length < sizeof(header) - 1u || memcmp(bytes, header, sizeof(header) - 1u) != 0) return false;
    size_t position = sizeof(header) - 1u;
    bool saw_active = false;
    while (position < length) {
        size_t end = position;
        while (end < length && bytes[end] != '\n') end++;
        size_t line_length = end - position;
        const char *line = bytes + position;
        if (line_length == 0) {
            position = end + 1u;
            continue;
        }
        if (line_length > 7 && memcmp(line, "active=", 7) == 0) {
            char number[16];
            if (line_length - 7u >= sizeof(number)) return false;
            copy_bounded(number, sizeof(number), line + 7, line_length - 7u);
            if (!parse_unsigned_text(number, WORKSPACE_MAX_TABS - 1u, &snapshot->active_slot)) return false;
            saw_active = true;
        } else if (line_length > 4 && memcmp(line, "tab=", 4) == 0) {
            const char *fields[3];
            size_t lengths[3];
            size_t count = split_fields(line + 4, line_length - 4u, '\t', fields, lengths, 3);
            if (count < 2) return false;
            unsigned slot;
            if (!field_unsigned(fields[0], lengths[0], WORKSPACE_MAX_TABS - 1u, &slot)) return false;
            WorkspaceTabSnapshot *tab = &snapshot->tabs[slot];
            if (tab->present) return false;
            tab->present = true;
            tab->slot = slot;
            if (!field_text(fields[1], lengths[1], tab->title, sizeof(tab->title)) && lengths[1] != 0) return false;
            if (lengths[1] == 0) tab->title[0] = '\0';
            snapshot->tab_count++;
        } else if (line_length > 7 && memcmp(line, "layout=", 7) == 0) {
            const char *fields[4];
            size_t lengths[4];
            size_t count = split_fields(line + 7, line_length - 7u, ',', fields, lengths, 4);
            if (count != 4) return false;
            unsigned slot;
            if (!field_unsigned(fields[0], lengths[0], WORKSPACE_MAX_TABS - 1u, &slot)) return false;
            WorkspaceTabSnapshot *tab = &snapshot->tabs[slot];
            if (!field_int(fields[1], lengths[1], &tab->root)) return false;
            if (!field_int(fields[2], lengths[2], &tab->active_node)) return false;
            if (!field_unsigned(fields[3], lengths[3], WORKSPACE_MAX_PANES, &tab->pane_count)) return false;
        } else if (line_length > 5 && memcmp(line, "node=", 5) == 0) {
            const char *fields[8];
            size_t lengths[8];
            size_t count = split_fields(line + 5, line_length - 5u, ',', fields, lengths, 8);
            if (count != 8) return false;
            unsigned slot;
            unsigned id;
            if (!field_unsigned(fields[0], lengths[0], WORKSPACE_MAX_TABS - 1u, &slot)) return false;
            if (!field_unsigned(fields[1], lengths[1], WORKSPACE_MAX_NODES - 1u, &id)) return false;
            WorkspaceNodeSnapshot *node = &snapshot->tabs[slot].nodes[id];
            unsigned vertical = 0;
            int pane_index = 0;
            unsigned ratio = 0;
            if (!field_unsigned(fields[2], lengths[2], 1u, &vertical)) return false;
            if (!field_int(fields[3], lengths[3], &node->parent)) return false;
            if (!field_int(fields[4], lengths[4], &node->first)) return false;
            if (!field_int(fields[5], lengths[5], &node->second)) return false;
            if (!field_int(fields[6], lengths[6], &pane_index)) return false;
            if (pane_index < -1 || pane_index >= (int)WORKSPACE_MAX_PANES) return false;
            if (!field_unsigned(fields[7], lengths[7], 100u, &ratio)) return false;
            node->active = true;
            node->vertical = vertical != 0;
            node->pane_index = pane_index;
            node->ratio = (uint8_t)ratio;
        } else if (line_length > 5 && memcmp(line, "pane=", 5) == 0) {
            const char *fields[4];
            size_t lengths[4];
            size_t count = split_fields(line + 5, line_length - 5u, '\t', fields, lengths, 4);
            if (count < 2) return false;
            unsigned tab_slot;
            unsigned pane_index;
            {
                const char *pair[2];
                size_t pair_lengths[2];
                if (split_fields(fields[0], lengths[0], '.', pair, pair_lengths, 2) != 2) return false;
                if (!field_unsigned(pair[0], pair_lengths[0], WORKSPACE_MAX_TABS - 1u, &tab_slot)) return false;
                if (!field_unsigned(pair[1], pair_lengths[1], WORKSPACE_MAX_PANES - 1u, &pane_index)) return false;
            }
            if (snapshot->pane_total >= WORKSPACE_MAX_PANES) return false;
            WorkspacePaneSnapshot *pane = NULL;
            for (unsigned index = 0; index < WORKSPACE_MAX_PANES; index++) {
                if (!snapshot->panes[index].present) {
                    pane = &snapshot->panes[index];
                    break;
                }
            }
            if (pane == NULL) return false;
            pane->present = true;
            pane->tab_slot = tab_slot;
            pane->pane_index = pane_index;
            if (lengths[1] != 0 && !field_text(fields[1], lengths[1], pane->working_directory, sizeof(pane->working_directory))) return false;
            if (count >= 3 && lengths[2] != 0) {
                if (!parse_hex_bytes(fields[2], lengths[2], pane->scrollback,
                                     sizeof(pane->scrollback), &pane->scrollback_length)) return false;
            }
            snapshot->pane_total++;
        } else if (line_length > 7 && memcmp(line, "window=", 7) == 0) {
            unsigned width = 0;
            unsigned height = 0;
            const char *xsep = memchr(line + 7, 'x', line_length - 7u);
            if (xsep == NULL) return false;
            char number[16];
            size_t wlen = (size_t)(xsep - (line + 7));
            size_t hlen = line_length - 7u - wlen - 1u;
            if (wlen >= sizeof(number) || hlen >= sizeof(number) || hlen == 0) return false;
            copy_bounded(number, sizeof(number), line + 7, wlen);
            if (!parse_unsigned_text(number, 16384u, &width)) return false;
            copy_bounded(number, sizeof(number), xsep + 1, hlen);
            if (!parse_unsigned_text(number, 16384u, &height)) return false;
            snapshot->window_width = width;
            snapshot->window_height = height;
        } else {
            return false;
        }
        position = end < length ? end + 1u : end;
    }
    /* structural validation of the layout trees: node links are ints parsed
       with a loose bound, so a crafted file could otherwise index the
       fixed-size nodes[] out of range or form a cycle — the consumers
       recurse over first/second without depth checks. every link must be
       -1 or an in-range index of an active node, a node may not link to
       itself, and parent chains must terminate within the node count. */
    for (unsigned slot = 0; slot < WORKSPACE_MAX_TABS; slot++) {
        const WorkspaceTabSnapshot *tab = &snapshot->tabs[slot];
        if (!tab->present) continue;
        for (unsigned idx = 0; idx < WORKSPACE_MAX_NODES; idx++) {
            const WorkspaceNodeSnapshot *node = &tab->nodes[idx];
            if (!node->active) continue;
            int links[3] = {node->parent, node->first, node->second};
            for (unsigned l = 0; l < 3; l++) {
                int link = links[l];
                /* signed comparison throughout: converting a negative link
                   to unsigned first would wrap -1 to UINT_MAX and reject
                   every leaf in the tree */
                if (link < -1 || link >= (int)WORKSPACE_MAX_NODES) return false;
                if (link == (int)idx) return false;
                if (link >= 0 && !tab->nodes[link].active) return false;
            }
            /* walk the parent chain; a cycle never reaches -1 */
            int cursor = node->parent;
            unsigned steps = 0;
            while (cursor >= 0) {
                if (++steps > WORKSPACE_MAX_NODES) return false;
                if (!tab->nodes[cursor].active) return false;
                int next = tab->nodes[cursor].parent;
                if (next == cursor) return false;
                cursor = next;
            }
        }
        if (tab->root < -1 || tab->root >= (int)WORKSPACE_MAX_NODES) return false;
        if (tab->active_node < -1 || tab->active_node >= (int)WORKSPACE_MAX_NODES) return false;
        /* child-graph acyclicity: the consumers recurse first/second without
           depth limits, so a cycle among child links would overflow the
           stack. iterative DFS with a visited mask — any revisit rejects.
           only reachable structure matters; unreachable junk is inert */
        if (tab->root >= 0) {
            unsigned visited = 0;
            int stack[WORKSPACE_MAX_NODES];
            unsigned depth = 0;
            stack[depth++] = tab->root;
            while (depth != 0) {
                int current = stack[--depth];
                if (current < 0) continue;
                unsigned bit = 1u << (unsigned)current;
                if ((visited & bit) != 0) return false;
                visited |= bit;
                const WorkspaceNodeSnapshot *node = &tab->nodes[current];
                if (node->first >= 0) {
                    if (depth >= WORKSPACE_MAX_NODES) return false;
                    stack[depth++] = node->first;
                }
                if (node->second >= 0) {
                    if (depth >= WORKSPACE_MAX_NODES) return false;
                    stack[depth++] = node->second;
                }
            }
        }
    }
    return saw_active && snapshot->tab_count != 0 && snapshot->tabs[snapshot->active_slot].present;
}

size_t workspace_snapshot_serialize(const WorkspaceSnapshot *snapshot, char *destination, size_t capacity)
{
    size_t required = 0;
    int length = snprintf(destination, capacity, "niatemu-session-v2\nactive=%u\n", snapshot->active_slot);
    if (length < 0) return 0;
    required += (size_t)length;
    if (snapshot->window_width != 0 && snapshot->window_height != 0) {
        size_t remaining0 = required < capacity ? capacity - required : 0;
        char *position0 = destination != NULL && remaining0 != 0 ? destination + required : NULL;
        length = snprintf(position0, remaining0, "window=%ux%u\n", snapshot->window_width, snapshot->window_height);
        if (length < 0) return 0;
        required += (size_t)length;
    }
    for (unsigned slot = 0; slot < WORKSPACE_MAX_TABS; slot++) {
        const WorkspaceTabSnapshot *tab = &snapshot->tabs[slot];
        if (!tab->present) continue;
        size_t remaining = required < capacity ? capacity - required : 0;
        char *position = destination != NULL && remaining != 0 ? destination + required : NULL;
        length = snprintf(position, remaining, "tab=%u\t%s\n", slot, tab->title);
        if (length < 0) return 0;
        required += (size_t)length;
        remaining = required < capacity ? capacity - required : 0;
        position = destination != NULL && remaining != 0 ? destination + required : NULL;
        length = snprintf(position, remaining, "layout=%u,%d,%d,%u\n", slot, tab->root, tab->active_node, tab->pane_count);
        if (length < 0) return 0;
        required += (size_t)length;
        for (unsigned node_index = 0; node_index < WORKSPACE_MAX_NODES; node_index++) {
            const WorkspaceNodeSnapshot *node = &tab->nodes[node_index];
            if (!node->active) continue;
            remaining = required < capacity ? capacity - required : 0;
            position = destination != NULL && remaining != 0 ? destination + required : NULL;
            length = snprintf(position, remaining, "node=%u,%u,%u,%d,%d,%d,%d,%u\n",
                              slot, node_index, node->vertical ? 1u : 0u,
                              node->parent, node->first, node->second, node->pane_index, (unsigned)node->ratio);
            if (length < 0) return 0;
            required += (size_t)length;
        }
    }
    static const char digits[] = "0123456789abcdef";
    for (unsigned index = 0; index < WORKSPACE_MAX_PANES; index++) {
        const WorkspacePaneSnapshot *pane = &snapshot->panes[index];
        if (!pane->present) continue;
        size_t remaining = required < capacity ? capacity - required : 0;
        char *position = destination != NULL && remaining != 0 ? destination + required : NULL;
        length = snprintf(position, remaining, "pane=%u.%u\t%s", pane->tab_slot, pane->pane_index, pane->working_directory);
        if (length < 0) return 0;
        required += (size_t)length;
        if (pane->scrollback_length != 0) {
            remaining = required < capacity ? capacity - required : 0;
            position = destination != NULL && remaining != 0 ? destination + required : NULL;
            if (position != NULL && remaining != 0) {
                position[0] = '\t';
                size_t hex_limit = (remaining - 1u) / 2u;
                size_t amount = pane->scrollback_length < hex_limit ? pane->scrollback_length : hex_limit;
                for (size_t byte_index = 0; byte_index < amount; byte_index++) {
                    position[1u + byte_index * 2u] = digits[pane->scrollback[byte_index] >> 4];
                    position[2u + byte_index * 2u] = digits[pane->scrollback[byte_index] & 15u];
                }
            }
            required += 1u + pane->scrollback_length * 2u;
        }
        remaining = required < capacity ? capacity - required : 0;
        position = destination != NULL && remaining != 0 ? destination + required : NULL;
        if (position != NULL && remaining != 0) position[0] = '\n';
        required++;
    }
    return required;
}

bool workspace_snapshot_write_fd(int fd, const WorkspaceSnapshot *snapshot)
{
    size_t capacity = 65536u + WORKSPACE_MAX_PANES * WORKSPACE_SCROLLBACK_CAPACITY * 2u;
    char *serialized = malloc(capacity);
    if (serialized == NULL) return false;
    size_t length = workspace_snapshot_serialize(snapshot, serialized, capacity);
    if (length == 0 || length >= capacity) {
        free(serialized);
        return false;
    }
    if (ftruncate(fd, 0) != 0) {
        free(serialized);
        return false;
    }
    size_t written = 0;
    while (written < length) {
        ssize_t result = pwrite(fd, serialized + written, length - written, (off_t)written);
        if (result <= 0) {
            free(serialized);
            return false;
        }
        written += (size_t)result;
    }
    free(serialized);
    return true;
}
