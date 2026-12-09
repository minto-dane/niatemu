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

size_t term_encode_mouse(TermMode modes, unsigned code, unsigned column, unsigned row, bool release,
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
static uint32_t special_key_pua(TermKey key)
{
    switch (key) {
    case TERM_KEY_HOME: return 0xff50u - 0x1d00u;
    case TERM_KEY_LEFT: return 0xff51u - 0x1d00u;
    case TERM_KEY_UP: return 0xff52u - 0x1d00u;
    case TERM_KEY_RIGHT: return 0xff53u - 0x1d00u;
    case TERM_KEY_DOWN: return 0xff54u - 0x1d00u;
    case TERM_KEY_PAGEUP: return 0xff55u - 0x1d00u;
    case TERM_KEY_PAGEDOWN: return 0xff56u - 0x1d00u;
    case TERM_KEY_END: return 0xff57u - 0x1d00u;
    case TERM_KEY_INSERT: return 0xff63u - 0x1d00u;
    case TERM_KEY_DELETE: return 0xffffu - 0x1d00u;
    case TERM_KEY_F1: return 0xffbeu - 0x1d00u;
    case TERM_KEY_F2: return 0xffbfu - 0x1d00u;
    case TERM_KEY_F3: return 0xffc0u - 0x1d00u;
    case TERM_KEY_F4: return 0xffc1u - 0x1d00u;
    case TERM_KEY_F5: return 0xffc2u - 0x1d00u;
    case TERM_KEY_F6: return 0xffc3u - 0x1d00u;
    case TERM_KEY_F7: return 0xffc4u - 0x1d00u;
    case TERM_KEY_F8: return 0xffc5u - 0x1d00u;
    case TERM_KEY_F9: return 0xffc6u - 0x1d00u;
    case TERM_KEY_F10: return 0xffc7u - 0x1d00u;
    case TERM_KEY_F11: return 0xffc8u - 0x1d00u;
    case TERM_KEY_F12: return 0xffc9u - 0x1d00u;
    default: return 0;
    }
}

static size_t write_modified_scalar(uint32_t scalar, unsigned modifier, bool csi_u_format,
                                    uint8_t *destination, size_t capacity)
{
    char formatted[48];
    int length;
    if (csi_u_format) {
        length = snprintf(formatted, sizeof(formatted), "\x1b[%u;%uu", scalar, modifier);
    } else {
        length = snprintf(formatted, sizeof(formatted), "\x1b[27;%u;%u~", modifier, scalar);
    }
    return length < 0 ? 0 : write_bytes(destination, capacity, formatted, (size_t)length);
}

static size_t write_legacy_special(uint8_t *destination, size_t capacity,
                                   unsigned number, char final, bool application_cursor,
                                   bool ss3_unmodified)
{
    if (application_cursor && ss3_unmodified) {
        char bytes[3] = {0x1b, 'O', final};
        return write_bytes(destination, capacity, bytes, 3);
    }
    if (number == 0) {
        char bytes[3] = {0x1b, '[', final};
        return write_bytes(destination, capacity, bytes, 3);
    }
    return write_format(destination, capacity, number, 0, '~');
}

static size_t write_mode_special(uint8_t *destination, size_t capacity,
                                 unsigned number, unsigned modifier, char final, int mode)
{
    char formatted[40];
    int length;
    if (mode == 0 || mode == 1) {
        if (number == 0) {
            length = snprintf(formatted, sizeof(formatted), "\x1b[%u%c", modifier, final);
        } else {
            length = snprintf(formatted, sizeof(formatted), "\x1b[%u;%u%c", number, modifier, final);
        }
    } else if (mode == 3) {
        length = number == 0
            ? snprintf(formatted, sizeof(formatted), "\x1b[>1;%u%c", modifier, final)
            : snprintf(formatted, sizeof(formatted), "\x1b[>%u;%u%c", number, modifier, final);
    } else {
        if (number == 0) {
            length = snprintf(formatted, sizeof(formatted), "\x1b[1;%u%c", modifier, final);
        } else {
            length = snprintf(formatted, sizeof(formatted), "\x1b[%u;%u%c", number, modifier, final);
        }
    }
    return length < 0 ? 0 : write_bytes(destination, capacity, formatted, (size_t)length);
}

size_t term_encode_xterm_keysym(uint32_t keysym, uint8_t modifiers, bool csi_u_format,
                                uint8_t *destination, size_t capacity)
{
    if ((modifiers & ~(TERM_KEYMOD_SHIFT | TERM_KEYMOD_ALT | TERM_KEYMOD_CTRL)) != 0 ||
        keysym < 0xfd00u || keysym > 0xffffu) {
        return 0;
    }
    uint32_t scalar = keysym - 0x1d00u;
    unsigned modifier = xterm_modifier(modifiers);
    if (modifier == 0) modifier = 1;
    return write_modified_scalar(scalar, modifier, csi_u_format, destination, capacity);
}


size_t term_encode_key(TermKey key, uint8_t modifiers, bool application_cursor,
                       uint8_t *destination, size_t capacity)
{
    TermSpecialKeyOptions options = {
        .modify_cursor_keys = 2,
        .modify_function_keys = 2,
        .ignore_cursor_modifiers = 0,
        .ignore_function_modifiers = 0,
        .format_cursor_keys = false,
        .format_function_keys = false,
        .backarrow_sends_backspace = false,
        .automatic_newline = false,
        .delete_sends_del = false,
    };
    return term_encode_key_options(key, modifiers, application_cursor, &options, destination, capacity);
}

size_t term_encode_key_options(TermKey key, uint8_t modifiers, bool application_cursor,
                               const TermSpecialKeyOptions *options,
                               uint8_t *destination, size_t capacity)
{
    if ((modifiers & ~(TERM_KEYMOD_SHIFT | TERM_KEYMOD_ALT | TERM_KEYMOD_CTRL)) != 0 || options == NULL) {
        return 0;
    }
    if (key == TERM_KEY_TAB && modifiers == TERM_KEYMOD_SHIFT) {
        return write_bytes(destination, capacity, "\x1b[Z", 3);
    }
    if (key == TERM_KEY_ENTER) {
        return write_bytes(destination, capacity,
                           options->automatic_newline ? "\r\n" : "\r",
                           options->automatic_newline ? 2 : 1);
    }
    if (key == TERM_KEY_BACKSPACE) {
        return write_bytes(destination, capacity,
                           options->backarrow_sends_backspace ? "\x08" : "\x7f", 1);
    }
    if (key == TERM_KEY_TAB) return write_bytes(destination, capacity, "\t", 1);
    if (key == TERM_KEY_ESCAPE) return write_bytes(destination, capacity, "\x1b", 1);

    bool function_key = key >= TERM_KEY_F1 && key <= TERM_KEY_F12;
    int mode = function_key ? options->modify_function_keys : options->modify_cursor_keys;
    uint8_t ignore = function_key ? options->ignore_function_modifiers : options->ignore_cursor_modifiers;
    bool csi_u_format = function_key ? options->format_function_keys : options->format_cursor_keys;
    if (mode >= 4) {
        uint32_t scalar = special_key_pua(key);
        if (scalar == 0) return 0;
        uint8_t encoded_modifiers = (uint8_t)(modifiers & ~ignore);
        unsigned modifier = xterm_modifier(encoded_modifiers);
        if (modifier == 0) modifier = 1;
        return write_modified_scalar(scalar, modifier, csi_u_format, destination, capacity);
    }

    unsigned modifier = xterm_modifier((uint8_t)(modifiers & ~ignore));
    if (mode < 0) modifier = 0;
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
        bool ss3 = (final >= 'A' && final <= 'D') || (key >= TERM_KEY_F1 && key <= TERM_KEY_F4);
        if (modifier == 0) {
            return write_legacy_special(destination, capacity, 0, final, application_cursor || function_key, ss3);
        }
        return write_mode_special(destination, capacity, 0, modifier, final, mode);
    }

    if (key == TERM_KEY_DELETE && options->delete_sends_del && modifier == 0) {
        return write_bytes(destination, capacity, "\x7f", 1);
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
    char final_tilde = '~';
    if (modifier == 0) return write_format(destination, capacity, number, 0, final_tilde);
    return write_mode_special(destination, capacity, number, modifier, final_tilde, mode);
}
