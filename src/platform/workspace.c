#define _POSIX_C_SOURCE 200809L

#include "platform/workspace.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

void workspace_snapshot_init(WorkspaceSnapshot *snapshot)
{
    memset(snapshot, 0, sizeof(*snapshot));
}

static bool parse_unsigned_text(const char *text, unsigned maximum, unsigned *out)
{
    if (*text == '\0') return false;
    unsigned value = 0;
    for (const char *p = text; *p != '\0'; p++) {
        if (*p < '0' || *p > '9') return false;
        unsigned digit = (unsigned)(*p - '0');
        if (value > (maximum - digit) / 10u) return false;
        value = value * 10u + digit;
    }
    *out = value;
    return true;
}

static void copy_bounded(char *destination, size_t capacity, const char *source, size_t length)
{
    if (length >= capacity) length = capacity - 1u;
    memcpy(destination, source, length);
    destination[length] = '\0';
}

bool workspace_snapshot_parse(WorkspaceSnapshot *snapshot, const char *bytes, size_t length)
{
    workspace_snapshot_init(snapshot);
    const char header[] = "aegis-session-v1\n";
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
            const char *first = memchr(line + 4, '\t', line_length - 4u);
            if (first == NULL) return false;
            size_t number_length = (size_t)(first - (line + 4));
            char number[16];
            if (number_length >= sizeof(number)) return false;
            copy_bounded(number, sizeof(number), line + 4, number_length);
            unsigned slot;
            if (!parse_unsigned_text(number, WORKSPACE_MAX_TABS - 1u, &slot)) return false;
            const char *second = memchr(first + 1, '\t', (size_t)(line + line_length - first - 1));
            if (second == NULL) return false;
            WorkspaceTabSnapshot *tab = &snapshot->tabs[slot];
            if (tab->present) return false;
            tab->present = true;
            tab->slot = slot;
            copy_bounded(tab->title, sizeof(tab->title), first + 1, (size_t)(second - first - 1));
            copy_bounded(tab->working_directory, sizeof(tab->working_directory), second + 1,
                         (size_t)(line + line_length - second - 1));
            snapshot->tab_count++;
        } else {
            return false;
        }
        position = end < length ? end + 1u : end;
    }
    return saw_active && snapshot->tab_count != 0 && snapshot->tabs[snapshot->active_slot].present;
}

size_t workspace_snapshot_serialize(const WorkspaceSnapshot *snapshot, char *destination, size_t capacity)
{
    size_t required = 0;
    int length = snprintf(destination, capacity, "aegis-session-v1\nactive=%u\n", snapshot->active_slot);
    if (length < 0) return 0;
    required += (size_t)length;
    for (unsigned slot = 0; slot < WORKSPACE_MAX_TABS; slot++) {
        const WorkspaceTabSnapshot *tab = &snapshot->tabs[slot];
        if (!tab->present) continue;
        size_t remaining = required < capacity ? capacity - required : 0;
        char *position = destination != NULL && remaining != 0 ? destination + required : NULL;
        length = snprintf(position, remaining, "tab=%u\t%s\t%s\n", slot, tab->title, tab->working_directory);
        if (length < 0) return 0;
        required += (size_t)length;
    }
    return required;
}

bool workspace_snapshot_write_fd(int fd, const WorkspaceSnapshot *snapshot)
{
    char serialized[65536];
    size_t length = workspace_snapshot_serialize(snapshot, serialized, sizeof(serialized));
    if (length == 0 || length >= sizeof(serialized)) return false;
    if (ftruncate(fd, 0) != 0) return false;
    size_t written = 0;
    while (written < length) {
        ssize_t result = pwrite(fd, serialized + written, length - written, (off_t)written);
        if (result <= 0) return false;
        written += (size_t)result;
    }
    return true;
}
