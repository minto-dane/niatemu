#ifndef NIATEMU_CORE_TERM_H
#define NIATEMU_CORE_TERM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t TermScalar;

typedef enum TermColorKind {
    TERM_COLOR_DEFAULT = 0,
    TERM_COLOR_INDEXED = 1,
    TERM_COLOR_RGB = 2,
} TermColorKind;

typedef struct TermColor {
    uint8_t kind;
    uint8_t index;
    uint8_t r;
    uint8_t g;
    uint8_t b;
} TermColor;

static inline uint32_t term_color_pack(TermColor color)
{
    if (color.kind == TERM_COLOR_INDEXED) {
        return (1u << 30u) | color.index;
    }
    if (color.kind == TERM_COLOR_RGB) {
        return (2u << 30u) | ((uint32_t)color.r << 16u) | ((uint32_t)color.g << 8u) | color.b;
    }
    return 0;
}

static inline TermColor term_color_unpack(uint32_t packed)
{
    uint32_t kind = packed >> 30u;
    if (kind == 1u) {
        return (TermColor){TERM_COLOR_INDEXED, (uint8_t)(packed & 0xffu), 0, 0, 0};
    }
    if (kind == 2u) {
        return (TermColor){TERM_COLOR_RGB, 0,
                           (uint8_t)((packed >> 16u) & 0xffu),
                           (uint8_t)((packed >> 8u) & 0xffu),
                           (uint8_t)(packed & 0xffu)};
    }
    return (TermColor){TERM_COLOR_DEFAULT, 0, 0, 0, 0};
}

typedef enum TermAttr {
    TERM_ATTR_NONE = 0,
    TERM_ATTR_BOLD = 1u << 0,
    TERM_ATTR_FAINT = 1u << 1,
    TERM_ATTR_ITALIC = 1u << 2,
    TERM_ATTR_UNDERLINE = 1u << 3,
    TERM_ATTR_BLINK = 1u << 4,
    TERM_ATTR_INVERSE = 1u << 5,
    TERM_ATTR_CONCEAL = 1u << 6,
    TERM_ATTR_STRIKE = 1u << 7,
    TERM_ATTR_UNDERLINE_DOUBLE = 1u << 8,
    TERM_ATTR_UNDERLINE_CURLY = 1u << 9,
    TERM_ATTR_UNDERLINE_DOTTED = 1u << 10,
    TERM_ATTR_UNDERLINE_DASHED = 1u << 11,
    TERM_ATTR_PROTECTED = 1u << 12,
    TERM_ATTR_OVERLINE = 1u << 13,
} TermAttr;

typedef struct TermCell {
    TermScalar scalar;
    uint8_t width;
    bool continuation;
    bool drawn;
    uint8_t reserved; /* keep cell comparisons free of implicit padding */
    uint16_t attrs;
    uint16_t hyperlink;
    uint32_t foreground;
    uint32_t background;
} TermCell;

typedef struct TermCellPoint {
    uint16_t row;
    uint16_t column;
} TermCellPoint;

typedef struct TermConfig {
    uint16_t columns;
    uint16_t rows;
    uint16_t max_columns;
    uint16_t max_rows;
    uint16_t scrollback_lines;
    bool ambiguous_width_wide;
} TermConfig;

typedef enum TermError {
    TERM_ERROR_NONE = 0,
    TERM_ERROR_INVALID_CONFIG,
    TERM_ERROR_ALLOCATION,
    TERM_ERROR_SIZE,
} TermError;

typedef enum TermEvent {
    TERM_EVENT_NONE = 0,
    TERM_EVENT_BELL = 1u << 0,
    TERM_EVENT_SCREEN_CHANGED = 1u << 1,
    TERM_EVENT_CURSOR_CHANGED = 1u << 2,
    TERM_EVENT_SCROLLBACK_CHANGED = 1u << 3,
    TERM_EVENT_TITLE_CHANGED = 1u << 4,
    TERM_EVENT_OUTPUT_OVERFLOW = 1u << 5,
    TERM_EVENT_OSC52 = 1u << 6,
    TERM_EVENT_COLOR_CHANGED = 1u << 7,
    TERM_EVENT_SIZE_CHANGED = 1u << 8,
    TERM_EVENT_NOTIFICATION = 1u << 9,
    TERM_EVENT_IMAGE = 1u << 10,
    TERM_EVENT_PROGRESS = 1u << 11,
} TermEvent;

typedef uint64_t TermMode;
#define TERM_MODE_APPLICATION_CURSOR ((TermMode)(UINT64_C(1) << 0))
#define TERM_MODE_ORIGIN ((TermMode)(UINT64_C(1) << 1))
#define TERM_MODE_AUTOWRAP ((TermMode)(UINT64_C(1) << 2))
#define TERM_MODE_CURSOR_VISIBLE ((TermMode)(UINT64_C(1) << 3))
#define TERM_MODE_MOUSE_CLICK ((TermMode)(UINT64_C(1) << 4))
#define TERM_MODE_MOUSE_DRAG ((TermMode)(UINT64_C(1) << 5))
#define TERM_MODE_MOUSE_ANY ((TermMode)(UINT64_C(1) << 6))
#define TERM_MODE_MOUSE_SGR ((TermMode)(UINT64_C(1) << 7))
#define TERM_MODE_BRACKETED_PASTE ((TermMode)(UINT64_C(1) << 8))
#define TERM_MODE_FOCUS_EVENTS ((TermMode)(UINT64_C(1) << 9))
#define TERM_MODE_INSERT ((TermMode)(UINT64_C(1) << 10))
#define TERM_MODE_APPLICATION_KEYPAD ((TermMode)(UINT64_C(1) << 11))
#define TERM_MODE_MOUSE_X10 ((TermMode)(UINT64_C(1) << 12))
#define TERM_MODE_MOUSE_UTF8 ((TermMode)(UINT64_C(1) << 13))
#define TERM_MODE_MOUSE_URXVT ((TermMode)(UINT64_C(1) << 14))
#define TERM_MODE_MOUSE_PIXELS ((TermMode)(UINT64_C(1) << 15))
#define TERM_MODE_LEFT_RIGHT_MARGINS ((TermMode)(UINT64_C(1) << 16))
#define TERM_MODE_REVERSE_WRAP ((TermMode)(UINT64_C(1) << 17))
#define TERM_MODE_REVERSE_WRAP_EXTENDED ((TermMode)(UINT64_C(1) << 18))
#define TERM_MODE_ALLOW_80_132 ((TermMode)(UINT64_C(1) << 19))
#define TERM_MODE_NO_CLEAR_ON_COLUMN_CHANGE ((TermMode)(UINT64_C(1) << 20))
#define TERM_MODE_132_COLUMNS ((TermMode)(UINT64_C(1) << 21))
#define TERM_MODE_REVERSE_VIDEO ((TermMode)(UINT64_C(1) << 22))
#define TERM_MODE_ALTERNATE_SCROLL ((TermMode)(UINT64_C(1) << 23))
#define TERM_MODE_SCROLL_ON_OUTPUT ((TermMode)(UINT64_C(1) << 24))
#define TERM_MODE_SCROLL_ON_KEYPRESS ((TermMode)(UINT64_C(1) << 25))
#define TERM_MODE_SYNCHRONIZED_OUTPUT ((TermMode)(UINT64_C(1) << 26))
#define TERM_MODE_CURSOR_BLINK_CONTROL ((TermMode)(UINT64_C(1) << 27))
#define TERM_MODE_ALTERNATE_SCREEN_SWITCH ((TermMode)(UINT64_C(1) << 28))
#define TERM_MODE_BACKARROW_SENDS_BACKSPACE ((TermMode)(UINT64_C(1) << 29))
#define TERM_MODE_KEYBOARD_LOCKED ((TermMode)(UINT64_C(1) << 30))
#define TERM_MODE_AUTOMATIC_NEWLINE ((TermMode)(UINT64_C(1) << 31))
#define TERM_MODE_DELETE_SENDS_DEL ((TermMode)(UINT64_C(1) << 32))
#define TERM_MODE_BELL_URGENT ((TermMode)(UINT64_C(1) << 33))
#define TERM_MODE_BELL_RAISES_WINDOW ((TermMode)(UINT64_C(1) << 34))
#define TERM_MODE_SELECT_TO_CLIPBOARD ((TermMode)(UINT64_C(1) << 35))
#define TERM_MODE_COLOR_SCHEME_NOTIFICATIONS ((TermMode)(UINT64_C(1) << 36))

typedef enum TermOsc52Target {
    TERM_OSC52_TARGET_CLIPBOARD = 1u << 0,
    TERM_OSC52_TARGET_PRIMARY = 1u << 1,
} TermOsc52Target;

typedef enum TermCursorStyle {
    TERM_CURSOR_BLOCK = 0,
    TERM_CURSOR_UNDERLINE = 1,
    TERM_CURSOR_BAR = 2,
} TermCursorStyle;

typedef enum TermScreen {
    TERM_SCREEN_NORMAL = 0,
    TERM_SCREEN_ALTERNATE = 1,
} TermScreen;

/* Kitty direct-transfer payloads are base64 text, so the inline table can
   carry up to 32 MiB of decoded PNG data inside a 48 MiB chunk buffer. */
#define TERM_IMAGE_PAYLOAD_CAPACITY (48u * 1024u * 1024u)

typedef struct TermTerminal TermTerminal;

TermTerminal *term_new(const TermConfig *config, TermError *error_out);
void term_free(TermTerminal *terminal);
size_t term_write(TermTerminal *terminal, const uint8_t *bytes, size_t length);
bool term_resize(TermTerminal *terminal, uint16_t columns, uint16_t rows);

uint16_t term_columns(const TermTerminal *terminal);
uint16_t term_rows(const TermTerminal *terminal);
TermCellPoint term_cursor(const TermTerminal *terminal);
bool term_wrap_pending(const TermTerminal *terminal);
const TermCell *term_cell_at(const TermTerminal *terminal, uint16_t row, uint16_t column);
/* contiguous visible row cells: returns a pointer to column 0 of the row and
   its width through columns_out (NULL when row is out of range). lets bulk
   consumers (the isolation parser's frame publisher) iterate a row without a
   per-cell API call and index computation — a large win when the core is
   compiled with Fil-C instrumentation */
const TermCell *term_row_cells(const TermTerminal *terminal, uint16_t row, uint16_t *columns_out);
const char *term_cell_hyperlink(const TermTerminal *terminal, const TermCell *cell);
size_t term_cell_grapheme(const TermTerminal *terminal, const TermCell *cell, uint32_t *scalars_out, size_t capacity);
uint32_t term_take_events(TermTerminal *terminal);
uint8_t term_osc52_targets(const TermTerminal *terminal);
size_t term_notification_copy_text(const TermTerminal *terminal, char *destination, size_t capacity);
size_t term_working_directory_copy(const TermTerminal *terminal, char *destination, size_t capacity);
size_t term_osc52_copy_text(const TermTerminal *terminal, char *destination, size_t capacity);
size_t term_take_output(TermTerminal *terminal, uint8_t *destination, size_t capacity);
uint16_t term_scrollback_count(const TermTerminal *terminal);
uint32_t term_scrollback_epoch(const TermTerminal *terminal);
uint16_t term_prompt_mark_count(const TermTerminal *terminal);
uint32_t term_prompt_mark(const TermTerminal *terminal, uint16_t index);
bool term_last_command_output_range(const TermTerminal *terminal, uint32_t *start_row, uint32_t *end_row);
const TermCell *term_scrollback_cell_at(const TermTerminal *terminal, uint16_t line_index, uint16_t column);
const TermCell *term_view_cell_at(const TermTerminal *terminal, uint16_t row, uint16_t column, uint16_t scroll_offset);
size_t term_line_copy_text(const TermTerminal *terminal, uint32_t line_index,
                            uint8_t *destination, size_t capacity);
typedef struct TermImagePlacementInfo {
    uint32_t logical_row;
    uint16_t column;
    uint16_t rows_span;
    uint16_t cols_span;
    uint32_t image_id;
    bool span_pending;
} TermImagePlacementInfo;

size_t term_image_placement_count(const TermTerminal *terminal);
bool term_image_is_placed(const TermTerminal *terminal, uint32_t image_id);
bool term_image_placement_at(const TermTerminal *terminal, size_t index, TermImagePlacementInfo *out);
bool term_image_set_span(TermTerminal *terminal, uint32_t image_id, uint16_t rows_span, uint16_t cols_span);
uint32_t term_image_event_id(const TermTerminal *terminal);
unsigned term_progress_state(const TermTerminal *terminal);
unsigned term_progress_value(const TermTerminal *terminal);
bool term_image_event_direct(const TermTerminal *terminal);
size_t term_image_copy_payload(const TermTerminal *terminal, char *destination, size_t capacity);
size_t term_image_payload_length(const TermTerminal *terminal);
void term_image_payload_release(TermTerminal *terminal);
bool term_image_event_sixel(const TermTerminal *terminal);
uint8_t *term_sixel_take_rgba(TermTerminal *terminal, int *width, int *height);

bool term_logical_row_wrapped(const TermTerminal *terminal, uint32_t row);
size_t term_logical_copy_rectangular(const TermTerminal *terminal,
                                     uint32_t top_row, uint16_t left_column,
                                     uint32_t bottom_row, uint16_t right_column,
                                     uint8_t *destination, size_t capacity);
size_t term_logical_copy_text(const TermTerminal *terminal,
                               uint32_t start_row, uint16_t start_column,
                               uint32_t end_row, uint16_t end_column,
                               uint8_t *destination, size_t capacity);
size_t term_view_copy_text(const TermTerminal *terminal, uint16_t scroll_offset,
                           uint16_t start_row, uint16_t start_column,
                           uint16_t end_row, uint16_t end_column,
                           uint8_t *destination, size_t capacity);
TermMode term_modes(const TermTerminal *terminal);
unsigned term_kitty_keyboard_flags(const TermTerminal *terminal);
void term_set_color_scheme_dark(TermTerminal *terminal, bool dark);
bool term_synchronized_output(const TermTerminal *terminal);
enum {
    TERM_KEY_CATEGORY_KEYBOARD = 0,
    TERM_KEY_CATEGORY_CURSOR = 1,
    TERM_KEY_CATEGORY_FUNCTION = 2,
    TERM_KEY_CATEGORY_KEYPAD = 3,
    TERM_KEY_CATEGORY_OTHER = 4,
    TERM_KEY_CATEGORY_MODIFIER = 6,
    TERM_KEY_CATEGORY_SPECIAL = 7,
};

int term_modify_key_mode(const TermTerminal *terminal, unsigned category);
unsigned term_modify_key_ignore(const TermTerminal *terminal, unsigned category);
unsigned term_format_key_mode(const TermTerminal *terminal, unsigned category);
unsigned term_modify_other_keys(const TermTerminal *terminal);
unsigned term_modify_other_keys_ignore(const TermTerminal *terminal);
unsigned term_format_other_keys(const TermTerminal *terminal);
TermScreen term_screen(const TermTerminal *terminal);
TermCursorStyle term_cursor_style(const TermTerminal *terminal);
bool term_cursor_blink(const TermTerminal *terminal);
const char *term_title(const TermTerminal *terminal);
void term_set_initial_colors(TermTerminal *terminal, const uint8_t foreground[3], const uint8_t background[3],
                             const uint8_t (*palette16)[3]);
void term_copy_palette(const TermTerminal *terminal, uint8_t (*palette)[3]);
void term_default_color_rgb(const TermTerminal *terminal, bool foreground, uint8_t rgb[3]);
void term_cursor_color_rgb(const TermTerminal *terminal, uint8_t rgb[3]);

bool term_validate_invariants(const TermTerminal *terminal);

#ifdef __cplusplus
}
#endif

#endif
