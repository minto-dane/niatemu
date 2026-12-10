#ifndef NIATEMU_CORE_INPUT_H
#define NIATEMU_CORE_INPUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core/term.h"

typedef enum TermKey {
    TERM_KEY_ENTER = 0,
    TERM_KEY_BACKSPACE,
    TERM_KEY_TAB,
    TERM_KEY_ESCAPE,
    TERM_KEY_UP,
    TERM_KEY_DOWN,
    TERM_KEY_RIGHT,
    TERM_KEY_LEFT,
    TERM_KEY_HOME,
    TERM_KEY_END,
    TERM_KEY_PAGEUP,
    TERM_KEY_PAGEDOWN,
    TERM_KEY_DELETE,
    TERM_KEY_INSERT,
    TERM_KEY_F1,
    TERM_KEY_F2,
    TERM_KEY_F3,
    TERM_KEY_F4,
    TERM_KEY_F5,
    TERM_KEY_F6,
    TERM_KEY_F7,
    TERM_KEY_F8,
    TERM_KEY_F9,
    TERM_KEY_F10,
    TERM_KEY_F11,
    TERM_KEY_F12,
} TermKey;

enum {
    TERM_KEYMOD_SHIFT = 1u << 0,
    TERM_KEYMOD_ALT = 1u << 1,
    TERM_KEYMOD_CTRL = 1u << 2,
};

size_t term_encode_mouse(TermMode modes, unsigned code, unsigned column, unsigned row, bool release,
                         uint8_t *destination, size_t capacity);
typedef struct TermModifiedKeyOptions {
    unsigned modify_other_keys;
    uint8_t ignore_modifiers;
    bool format_other_keys;
} TermModifiedKeyOptions;

size_t term_encode_modified_key(uint32_t scalar, uint8_t modifiers, unsigned modify_other_keys,
                                uint8_t *destination, size_t capacity);
size_t term_encode_modified_key_options(uint32_t scalar, uint8_t modifiers,
                                        const TermModifiedKeyOptions *options,
                                        uint8_t *destination, size_t capacity);
size_t term_encode_xterm_keysym(uint32_t keysym, uint8_t modifiers, bool csi_u_format,
                                uint8_t *destination, size_t capacity);
typedef struct TermSpecialKeyOptions {
    int modify_cursor_keys;
    int modify_function_keys;
    uint8_t ignore_cursor_modifiers;
    uint8_t ignore_function_modifiers;
    bool format_cursor_keys;
    bool format_function_keys;
    bool backarrow_sends_backspace;
    bool automatic_newline;
    bool delete_sends_del;
} TermSpecialKeyOptions;

size_t term_encode_key(TermKey key, uint8_t modifiers, bool application_cursor,
                       uint8_t *destination, size_t capacity);
size_t term_encode_key_options(TermKey key, uint8_t modifiers, bool application_cursor,
                               const TermSpecialKeyOptions *options,
                               uint8_t *destination, size_t capacity);

#endif
