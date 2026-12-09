#include "core/input.h"
#include "core/unicode.h"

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

static size_t append_mouse_utf8(uint8_t *destination, size_t capacity, size_t used, unsigned value)
{
    uint8_t encoded[4];
    size_t length = term_utf8_encode(value + 32u, encoded);
    if (destination != NULL && used + length <= capacity) {
        for (size_t i = 0; i < length; i++) {
            destination[used + i] = encoded[i];
        }
    }
    return used + length;
}

size_t term_encode_mouse(uint32_t modes, unsigned code, unsigned column, unsigned row, bool release,
                         uint8_t *destination, size_t capacity)
{
    if (release && (modes & TERM_MODE_MOUSE_X10) != 0) {
        return 0;
    }
    char formatted[64];
    if ((modes & (TERM_MODE_MOUSE_SGR | TERM_MODE_MOUSE_PIXELS)) != 0) {
        int length = snprintf(formatted, sizeof(formatted), "\x1b[<%u;%u;%u%c",
                              code, column, row, release ? 'm' : 'M');
        return length < 0 ? 0 : write_bytes(destination, capacity, formatted, (size_t)length);
    }
    if ((modes & TERM_MODE_MOUSE_URXVT) != 0) {
        int length = snprintf(formatted, sizeof(formatted), "\x1b[%u;%u;%uM",
                              code + 32u, column, row);
        return length < 0 ? 0 : write_bytes(destination, capacity, formatted, (size_t)length);
    }
    if ((modes & TERM_MODE_MOUSE_UTF8) != 0) {
        size_t used = 0;
        if (destination != NULL && capacity >= 3) {
            destination[0] = 0x1b;
            destination[1] = '[';
            destination[2] = 'M';
        }
        used = 3;
        used = append_mouse_utf8(destination, capacity, used, code);
        used = append_mouse_utf8(destination, capacity, used, column);
        used = append_mouse_utf8(destination, capacity, used, row);
        return used;
    }
    if (column > 223 || row > 223 || code > 95) {
        return 0;
    }
    uint8_t packed[6] = {0x1b, '[', 'M', (uint8_t)(code + 32u), (uint8_t)(column + 32u), (uint8_t)(row + 32u)};
    if (destination != NULL && capacity >= sizeof(packed)) {
        for (size_t i = 0; i < sizeof(packed); i++) destination[i] = packed[i];
    }
    return sizeof(packed);
}


size_t term_encode_modified_key(uint32_t scalar, uint8_t modifiers, unsigned modify_other_keys,
                                uint8_t *destination, size_t capacity)
{
    TermModifiedKeyOptions options = {
        .modify_other_keys = modify_other_keys,
        .ignore_modifiers = 0,
        .format_other_keys = false,
    };
    return term_encode_modified_key_options(scalar, modifiers, &options, destination, capacity);
}

size_t term_encode_modified_key_options(uint32_t scalar, uint8_t modifiers,
                                        const TermModifiedKeyOptions *options,
                                        uint8_t *destination, size_t capacity)
{
    if ((modifiers & ~(TERM_KEYMOD_SHIFT | TERM_KEYMOD_ALT | TERM_KEYMOD_CTRL)) != 0 ||
        scalar == 0 || scalar > 0x10ffffu || options == NULL || options->modify_other_keys == 0) {
        return 0;
    }
    bool encode = false;
    if (options->modify_other_keys == 1) {
        encode = (modifiers & TERM_KEYMOD_ALT) != 0;
    } else if (options->modify_other_keys == 2) {
        encode = modifiers != 0;
    } else if (options->modify_other_keys >= 3) {
        encode = true;
    }
    if (!encode) {
        return 0;
    }
    uint8_t encoded_modifiers = (uint8_t)(modifiers & ~options->ignore_modifiers);
    unsigned modifier = xterm_modifier(encoded_modifiers);
    if (modifier == 0) modifier = 1;
    char formatted[48];
    int length;
    if (options->format_other_keys) {
        length = snprintf(formatted, sizeof(formatted), "\x1b[%u;%uu", scalar, modifier);
    } else {
        length = snprintf(formatted, sizeof(formatted), "\x1b[27;%u;%u~", modifier, scalar);
    }
    return length < 0 ? 0 : write_bytes(destination, capacity, formatted, (size_t)length);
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
