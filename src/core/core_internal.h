#ifndef AEGIS_CORE_INTERNAL_H
#define AEGIS_CORE_INTERNAL_H

#include "core/term.h"
#include "core/unicode.h"

#define TERM_MAX_PARAMS 16u
#define TERM_MAX_SUBPARAMS 4u
#define TERM_STRING_CAPACITY 2048u
#define TERM_TITLE_CAPACITY 256u
#define TERM_OUTPUT_CAPACITY 4096u

typedef enum TermParserState {
    TERM_PARSER_GROUND = 0,
    TERM_PARSER_ESCAPE,
    TERM_PARSER_ESCAPE_INTERMEDIATE,
    TERM_PARSER_CSI,
    TERM_PARSER_STRING_OSC,
    TERM_PARSER_STRING_DCS,
    TERM_PARSER_STRING_SOS,
    TERM_PARSER_STRING_PM,
    TERM_PARSER_STRING_APC,
    TERM_PARSER_STRING_ESC,
} TermParserState;

typedef struct TermCsiParam {
    uint16_t value;
    bool present;
    uint16_t sub[TERM_MAX_SUBPARAMS];
    bool sub_present[TERM_MAX_SUBPARAMS];
    uint8_t sub_count;
} TermCsiParam;

typedef struct TermParser {
    TermParserState state;
    TermParserState string_state;
    TermUtf8Decoder utf8;
    TermCsiParam params[TERM_MAX_PARAMS];
    uint8_t param_count;
    uint8_t private_marker;
    uint8_t intermediate[4];
    uint8_t intermediate_count;
    bool malformed;
    uint8_t string[TERM_STRING_CAPACITY];
    uint16_t string_length;
    bool string_truncated;
} TermParser;

struct TermTerminal {
    uint16_t columns;
    uint16_t rows;
    uint16_t max_columns;
    uint16_t max_rows;
    uint16_t scrollback_limit;
    uint16_t scrollback_count;
    uint16_t scrollback_start;

    TermCell *normal_screen;
    uint16_t *normal_order;
    TermCell *alternate_screen;
    uint16_t *alternate_order;
    TermCell *screen;
    uint16_t *screen_order;
    TermCell *scrollback;
    uint16_t *scrollback_length;

    TermScreen active_screen;
    TermCellPoint cursor;
    TermCellPoint normal_cursor;
    TermCellPoint alternate_cursor;
    TermCellPoint saved_cursor;
    bool wrap_pending;
    bool normal_wrap_pending;
    bool alternate_wrap_pending;
    bool saved_wrap_pending;
    uint32_t modes;
    TermCursorStyle cursor_style;
    uint8_t g0_charset;
    uint8_t g1_charset;
    bool shift_g1;
    uint8_t tab_stops[1024u / 8u];
    uint16_t scroll_top;
    uint16_t scroll_bottom;

    TermCell pen;
    TermParser parser;

    uint8_t output[TERM_OUTPUT_CAPACITY];
    size_t output_length;
    uint32_t events;
    char title[TERM_TITLE_CAPACITY];
};

size_t terminal_index(const TermTerminal *terminal, uint16_t row, uint16_t column);
TermCell terminal_blank_like(const TermTerminal *terminal);
void terminal_clear_cell(TermTerminal *terminal, uint16_t row, uint16_t column);
void terminal_clear_range(TermTerminal *terminal, uint16_t row, uint16_t first, uint16_t last);
void terminal_clear_row(TermTerminal *terminal, uint16_t row);
void terminal_reset_row_lengths(TermTerminal *terminal);
void terminal_put_scalar(TermTerminal *terminal, uint32_t scalar);
void terminal_line_feed(TermTerminal *terminal);
void terminal_reverse_index(TermTerminal *terminal);
void terminal_carriage_return(TermTerminal *terminal);
void terminal_backspace(TermTerminal *terminal);
void terminal_tab(TermTerminal *terminal);
bool terminal_tab_stop_get(const TermTerminal *terminal, uint16_t column);
void terminal_tab_stop_set(TermTerminal *terminal, uint16_t column, bool enabled);
void terminal_save_cursor(TermTerminal *terminal);
void terminal_restore_cursor(TermTerminal *terminal);
void terminal_soft_reset(TermTerminal *terminal);
void terminal_execute_csi(TermTerminal *terminal, uint8_t final);
void terminal_execute_osc(TermTerminal *terminal, const uint8_t *bytes, size_t length, bool truncated);
void terminal_queue_output(TermTerminal *terminal, const char *bytes);
void terminal_parser_byte(TermTerminal *terminal, uint8_t byte);

void grid_scroll_up(TermTerminal *terminal, uint16_t amount);
void grid_scroll_down(TermTerminal *terminal, uint16_t amount);
void grid_insert_lines(TermTerminal *terminal, uint16_t amount);
void grid_delete_lines(TermTerminal *terminal, uint16_t amount);
void grid_insert_cells(TermTerminal *terminal, uint16_t amount);
void grid_delete_cells(TermTerminal *terminal, uint16_t amount);
void grid_erase_cells(TermTerminal *terminal, uint16_t amount);
void grid_normalize_wide_row(TermTerminal *terminal, uint16_t row);

#endif
