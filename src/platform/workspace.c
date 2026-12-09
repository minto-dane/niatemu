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
            const char *cwd_begin = second + 1;
            size_t cwd_length = (size_t)(line + line_length - cwd_begin);
            const char *third = memchr(cwd_begin, '\t', cwd_length);
            if (third != NULL) cwd_length = (size_t)(third - cwd_begin);
            copy_bounded(tab->working_directory, sizeof(tab->working_directory), cwd_begin, cwd_length);
            if (third != NULL) {
                size_t hex_length = (size_t)(line + line_length - third - 1);
                if (!parse_hex_bytes(third + 1, hex_length, tab->scrollback,
                                     sizeof(tab->scrollback), &tab->scrollback_length)) return false;
            }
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
        length = snprintf(position, remaining, "tab=%u\t%s\t%s", slot, tab->title, tab->working_directory);
        if (length < 0) return 0;
        required += (size_t)length;
        if (tab->scrollback_length != 0) {
            remaining = required < capacity ? capacity - required : 0;
            position = destination != NULL && remaining != 0 ? destination + required : NULL;
            if (position != NULL && remaining != 0) {
                position[0] = '\t';
                size_t hex_limit = (remaining - 1u) / 2u;
                size_t amount = tab->scrollback_length < hex_limit ? tab->scrollback_length : hex_limit;
                static const char digits[] = "0123456789abcdef";
                for (size_t byte_index = 0; byte_index < amount; byte_index++) {
                    position[1u + byte_index * 2u] = digits[tab->scrollback[byte_index] >> 4];
                    position[2u + byte_index * 2u] = digits[tab->scrollback[byte_index] & 15u];
                }
            }
            required += 1u + tab->scrollback_length * 2u;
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
    size_t capacity = 65536u + WORKSPACE_MAX_TABS * WORKSPACE_SCROLLBACK_CAPACITY * 2u;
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
