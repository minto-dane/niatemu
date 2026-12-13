#include "platform/drop_filter.h"

size_t drop_filter_text(const char *dropped, bool is_file, char *destination, size_t capacity)
{
    if (dropped == NULL || capacity == 0) return 0;
    size_t used = 0;
    if (is_file) {
        if (used + 1 >= capacity) goto finish;
        destination[used++] = '\'';
    }
    bool terminated = true;
    for (const char *cursor = dropped; *cursor != '\0'; cursor++) {
        char c = *cursor;
        if (c == '\n' || c == '\r') break;
        if ((unsigned char)c < 0x20u || (unsigned char)c == 0x7fu) {
            /* control bytes and DEL terminate a file payload — everything
               before them is a complete, quotable path — and are stripped
               entirely from plain text drops */
            if (!is_file) continue;
            break;
        }
        if (is_file && c == '\'') {
            /* end quote, escaped quote, reopen quote: shell-safe inside single quotes */
            if (used + 4 >= capacity) {
                terminated = false;
                break;
            }
            destination[used++] = '\'';
            destination[used++] = '\\';
            destination[used++] = '\'';
            destination[used++] = '\'';
            continue;
        }
        if (used + 1 >= capacity) {
            terminated = false;
            break;
        }
        destination[used++] = c;
    }
    if (is_file) {
        if (terminated && used + 2 < capacity) {
            destination[used++] = '\'';
            destination[used++] = ' ';
        } else if (!terminated) {
            /* an unterminated quote is a shell syntax error at best — never
               emit a partial path: either the whole quoted form fits or the
               drop is rejected entirely */
            used = 0;
        }
    }
finish:
    if (used < capacity) destination[used] = '\0';
    else destination[capacity - 1] = '\0';
    return used;
}
