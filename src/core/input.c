#include "core/input.h"

#include <stdio.h>

static size_t write_bytes(uint8_t *destination, size_t capacity, const char *bytes, size_t length)
{
    if (destination != NULL && capacity >= length) {
        for (size_t i = 0; i < length; i++) {
            destination[i] = (uint8_t)bytes[i];
        }
    }
    return length;
}

static size_t write_format(uint8_t *destination, size_t capacity, unsigned number, unsigned modifier, char final)
{
    char bytes[32];
    int length;
    if (modifier == 0) {
        length = number == 0 ? snprintf(bytes, sizeof(bytes), "\x1b[%c", final)
                             : snprintf(bytes, sizeof(bytes), "\x1b[%u%c", number, final);
    } else if (number == 0) {
        length = snprintf(bytes, sizeof(bytes), "\x1b[1;%u%c", modifier, final);
    } else {
        length = snprintf(bytes, sizeof(bytes), "\x1b[%u;%u%c", number, modifier, final);
    }
    if (length < 0) {
        return 0;
    }
    return write_bytes(destination, capacity, bytes, (size_t)length);
}

static unsigned xterm_modifier(uint8_t modifiers)
{
    unsigned value = 1;
    if ((modifiers & TERM_KEYMOD_SHIFT) != 0) value += 1;
    if ((modifiers & TERM_KEYMOD_ALT) != 0) value += 2;
    if ((modifiers & TERM_KEYMOD_CTRL) != 0) value += 4;
    return value == 1 ? 0 : value;
}

size_t term_encode_key(TermKey key, uint8_t modifiers, bool application_cursor,
                       uint8_t *destination, size_t capacity)
{
    if ((modifiers & ~(TERM_KEYMOD_SHIFT | TERM_KEYMOD_ALT | TERM_KEYMOD_CTRL)) != 0) {
        return 0;
    }
    if (key == TERM_KEY_TAB && modifiers == TERM_KEYMOD_SHIFT) {
        return write_bytes(destination, capacity, "\x1b[Z", 3);
    }
    if (key == TERM_KEY_ENTER) {
        return write_bytes(destination, capacity, "\r", 1);
    }
    if (key == TERM_KEY_BACKSPACE) {
        return write_bytes(destination, capacity, "\x7f", 1);
    }
    if (key == TERM_KEY_TAB) {
        return write_bytes(destination, capacity, "\t", 1);
    }
    if (key == TERM_KEY_ESCAPE) {
        return write_bytes(destination, capacity, "\x1b", 1);
    }

    unsigned modifier = xterm_modifier(modifiers);
    char final = 0;
    switch (key) {
    case TERM_KEY_UP: final = 'A'; break;
    case TERM_KEY_DOWN: final = 'B'; break;
    case TERM_KEY_RIGHT: final = 'C'; break;
    case TERM_KEY_LEFT: final = 'D'; break;
    case TERM_KEY_HOME: final = 'H'; break;
    case TERM_KEY_END: final = 'F'; break;
    case TERM_KEY_F1: final = 'P'; break;
    case TERM_KEY_F2: final = 'Q'; break;
    case TERM_KEY_F3: final = 'R'; break;
    case TERM_KEY_F4: final = 'S'; break;
    default: break;
    }
    if (final != 0) {
        if (modifier == 0 && application_cursor && final >= 'A' && final <= 'D') {
            char bytes[3] = {0x1b, 'O', final};
            return write_bytes(destination, capacity, bytes, 3);
        }
        if (modifier == 0 && key >= TERM_KEY_F1 && key <= TERM_KEY_F4) {
            char bytes[3] = {0x1b, 'O', final};
            return write_bytes(destination, capacity, bytes, 3);
        }
        return write_format(destination, capacity, 0, modifier, final);
    }

    unsigned number = 0;
    switch (key) {
    case TERM_KEY_INSERT: number = 2; break;
    case TERM_KEY_DELETE: number = 3; break;
    case TERM_KEY_PAGEUP: number = 5; break;
    case TERM_KEY_PAGEDOWN: number = 6; break;
    case TERM_KEY_F5: number = 15; break;
    case TERM_KEY_F6: number = 17; break;
    case TERM_KEY_F7: number = 18; break;
    case TERM_KEY_F8: number = 19; break;
    case TERM_KEY_F9: number = 20; break;
    case TERM_KEY_F10: number = 21; break;
    case TERM_KEY_F11: number = 23; break;
    case TERM_KEY_F12: number = 24; break;
    default: return 0;
    }
    return write_format(destination, capacity, number, modifier, '~');
}
