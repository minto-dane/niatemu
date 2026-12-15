#include "core/core_internal.h"

static void parser_reset_collect(TermTerminal *terminal)
{
    terminal->parser.param_count = 0;
    terminal->parser.private_marker = 0;
    terminal->parser.intermediate_count = 0;
    terminal->parser.malformed = false;
    for (unsigned i = 0; i < TERM_MAX_PARAMS; i++) {
        terminal->parser.params[i] = (TermCsiParam){0};
    }
}

static void parser_enter_string(TermTerminal *terminal, TermParserState state)
{
    terminal->parser.state = state;
    terminal->parser.string_state = state;
    terminal->parser.string_length = 0;
    terminal->parser.string_truncated = false;
    terminal->parser.string_bel_terminated = false;
}

static void parser_enter_csi(TermTerminal *terminal)
{
    parser_reset_collect(terminal);
    terminal->parser.state = TERM_PARSER_CSI;
}

static bool parser_is_string_state(TermParserState state)
{
    return state >= TERM_PARSER_STRING_OSC && state <= TERM_PARSER_STRING_APC;
}

static bool parser_string_is_sixel_params(const TermTerminal *terminal)
{
    for (uint16_t index = 0; index < terminal->parser.string_length; index++) {
        uint8_t byte = terminal->parser.string[index];
        if ((byte < (uint8_t)'0' || byte > (uint8_t)'9') && byte != (uint8_t)';') return false;
    }
    return true;
}

static void parser_append_string_byte(TermTerminal *terminal, uint8_t byte)
{
    if (terminal->sixel_active) {
        sixel_decoder_byte(&terminal->sixel_decoder, byte);
        return;
    }
    if (terminal->parser.string_state == TERM_PARSER_STRING_DCS && byte == (uint8_t)'q' &&
        terminal->parser.string_length <= 24u && parser_string_is_sixel_params(terminal)) {
        terminal->sixel_active = true;
        sixel_decoder_init(&terminal->sixel_decoder);
        return;
    }
    if (terminal->parser.string_length < TERM_STRING_CAPACITY) {
        terminal->parser.string[terminal->parser.string_length++] = byte;
    } else {
        terminal->parser.string_truncated = true;
    }
}

static void parser_finish_string(TermTerminal *terminal)
{
    terminal_break_grapheme(terminal);
    if (terminal->parser.string_state == TERM_PARSER_STRING_OSC) {
        terminal_execute_osc(terminal, terminal->parser.string, terminal->parser.string_length,
                             terminal->parser.string_truncated);
    } else if (terminal->parser.string_state == TERM_PARSER_STRING_DCS) {
        if (terminal->sixel_active) {
            terminal_finish_sixel(terminal);
        } else {
            terminal_execute_dcs(terminal, terminal->parser.string, terminal->parser.string_length,
                                 terminal->parser.string_truncated);
        }
    } else if (terminal->parser.string_state == TERM_PARSER_STRING_APC) {
        terminal_execute_apc(terminal, terminal->parser.string, terminal->parser.string_length,
                             terminal->parser.string_truncated);
    }
    terminal->parser.string_length = 0;
    terminal->parser.string_truncated = false;
    terminal->parser.state = TERM_PARSER_GROUND;
}

static TermCsiParam *parser_current_param(TermTerminal *terminal)
{
    if (terminal->parser.param_count == 0) {
        terminal->parser.param_count = 1;
    }
    unsigned index = terminal->parser.param_count - 1;
    if (index >= TERM_MAX_PARAMS) {
        index = TERM_MAX_PARAMS - 1;
    }
    TermCsiParam *param = &terminal->parser.params[index];
    if (param->sub_count == 0) {
        param->sub_count = 1;
    }
    return param;
}

static void parser_param_digit(TermTerminal *terminal, uint8_t digit)
{
    if (terminal->parser.intermediate_count != 0) {
        terminal->parser.malformed = true;
        return;
    }
    TermCsiParam *param = parser_current_param(terminal);
    uint8_t sub_index = (uint8_t)(param->sub_count - 1);
    uint16_t *value;
    bool *present;
    if (sub_index == 0) {
        value = &param->value;
        present = &param->present;
    } else {
        value = &param->sub[sub_index - 1];
        present = &param->sub_present[sub_index - 1];
    }
    uint32_t next = (uint32_t)(*present ? *value : 0) * 10u + digit;
    *value = next > UINT16_MAX ? UINT16_MAX : (uint16_t)next;
    *present = true;
}

static void parser_param_separator(TermTerminal *terminal)
{
    if (terminal->parser.intermediate_count != 0) {
        terminal->parser.malformed = true;
        return;
    }
    (void)parser_current_param(terminal);
    if (terminal->parser.param_count < TERM_MAX_PARAMS) {
        terminal->parser.param_count++;
    }
}

static void parser_subparam_separator(TermTerminal *terminal)
{
    if (terminal->parser.intermediate_count != 0) {
        terminal->parser.malformed = true;
        return;
    }
    TermCsiParam *param = parser_current_param(terminal);
    if (param->sub_count < TERM_MAX_SUBPARAMS + 1u) {
        param->sub_count++;
    }
}

static void parser_private_marker(TermTerminal *terminal, uint8_t byte)
{
    if (terminal->parser.param_count != 0 || terminal->parser.intermediate_count != 0 ||
        terminal->parser.private_marker != 0) {
        terminal->parser.malformed = true;
        return;
    }
    terminal->parser.private_marker = byte;
}

static void parser_intermediate(TermTerminal *terminal, uint8_t byte)
{
    if (terminal->parser.intermediate_count < sizeof(terminal->parser.intermediate)) {
        terminal->parser.intermediate[terminal->parser.intermediate_count++] = byte;
    } else {
        terminal->parser.malformed = true;
    }
}

static void parser_execute_csi(TermTerminal *terminal, uint8_t final)
{
    terminal_break_grapheme(terminal);
    if (!terminal->parser.malformed) {
        terminal_execute_csi(terminal, final);
    }
    terminal->parser.state = TERM_PARSER_GROUND;
}

static void fill_screen_with(TermTerminal *terminal, uint32_t scalar)
{
    for (uint16_t row = 0; row < terminal->rows; row++) {
        terminal_clear_row(terminal, row);
        for (uint16_t column = 0; column < terminal->columns; column++) {
            terminal->cursor = (TermCellPoint){row, column};
            terminal->wrap_pending = false;
            terminal_put_scalar(terminal, scalar);
        }
    }
    terminal->cursor = (TermCellPoint){0, 0};
    terminal->wrap_pending = false;
    terminal->events |= TERM_EVENT_SCREEN_CHANGED | TERM_EVENT_CURSOR_CHANGED;
}

static void parser_escape_final(TermTerminal *terminal, uint8_t byte)
{
    terminal_break_grapheme(terminal);
    if (terminal->parser.intermediate_count == 0) {
        switch (byte) {
        case '[':
            parser_enter_csi(terminal);
            return;
        case ']':
            parser_enter_string(terminal, TERM_PARSER_STRING_OSC);
            return;
        case 'P':
            parser_enter_string(terminal, TERM_PARSER_STRING_DCS);
            return;
        case 'X':
            parser_enter_string(terminal, TERM_PARSER_STRING_SOS);
            return;
        case '^':
            parser_enter_string(terminal, TERM_PARSER_STRING_PM);
            return;
        case '_':
            parser_enter_string(terminal, TERM_PARSER_STRING_APC);
            return;
        case '6':
            terminal_back_index(terminal);
            break;
        case '7':
            terminal_save_cursor(terminal);
            break;
        case '8':
            terminal_restore_cursor(terminal);
            break;
        case '9':
            terminal_forward_index(terminal);
            break;
        case 'D':
            terminal_line_feed(terminal);
            break;
        case 'M':
            terminal_reverse_index(terminal);
            break;
        case 'E':
            terminal_carriage_return(terminal);
            terminal_line_feed(terminal);
            break;
        case 'H':
            terminal_tab_stop_set(terminal, terminal->cursor.column, true);
            break;
        case 'c':
            terminal_soft_reset(terminal);
            for (uint16_t row = 0; row < terminal->rows; row++) {
                terminal_clear_row(terminal, row);
            }
            terminal->events |= TERM_EVENT_SCREEN_CHANGED;
            break;
        case '=':
            terminal->modes |= TERM_MODE_APPLICATION_KEYPAD;
            break;
        case '>':
            terminal->modes &= ~TERM_MODE_APPLICATION_KEYPAD;
            break;
        case 'n':
            terminal->gl_charset = 2;
            break;
        case 'o':
            terminal->gl_charset = 3;
            break;
        case 'N':
            terminal->single_shift = 2;
            break;
        case 'O':
            terminal->single_shift = 3;
            break;
        case 'Z':
            terminal_queue_output(terminal, "\x1b[?1;2c");
            break;
        default:
            break;
        }
    } else {
        uint8_t first = terminal->parser.intermediate[0];
        if (first == '#' && byte == '8') {
            fill_screen_with(terminal, 'E');
        }
        if ((byte == '0' || byte == 'B') &&
            (first == '(' || first == ')' || first == '*' || first == '+')) {
            unsigned set = first == '(' ? 0u : first == ')' ? 1u : first == '*' ? 2u : 3u;
            terminal->gsets[set] = byte;
        }
        /* Other intermediate sequences are consumed even when their target
           state is not yet implemented. */
    }
    terminal->parser.intermediate_count = 0;
    terminal->parser.state = TERM_PARSER_GROUND;
}

static void parser_control(TermTerminal *terminal, uint8_t byte)
{
    term_utf8_reset(&terminal->parser.utf8);
    terminal_break_grapheme(terminal);
    switch (byte) {
    case 0x00:
        break;
    case 0x07:
        terminal->events |= TERM_EVENT_BELL;
        break;
    case 0x08:
        terminal_backspace(terminal);
        break;
    case 0x09:
        terminal_tab(terminal);
        break;
    case 0x0a:
    case 0x0b:
    case 0x0c:
        terminal_line_feed(terminal);
        break;
    case 0x0d:
        terminal_carriage_return(terminal);
        break;
    case 0x0e:
        terminal->gl_charset = 1;
        break;
    case 0x0f:
        terminal->gl_charset = 0;
        break;
    case 0x18:
    case 0x1a:
        /* ECMA-48 5.3 / xterm: CAN and SUB abort any escape or control
           sequence in progress. they arrive here while inside ESCAPE,
           CSI or intermediate states — leaving the partial sequence
           alive would let the following bytes be reinterpreted as its
           final, which is both a spec deviation and a desync primitive */
        terminal->parser.intermediate_count = 0;
        terminal->parser.state = TERM_PARSER_GROUND;
        break;
    case 0x1b:
        terminal->parser.intermediate_count = 0;
        terminal->parser.state = TERM_PARSER_ESCAPE;
        break;
    default:
        break;
    }
}

static void parser_string_byte(TermTerminal *terminal, uint8_t byte)
{
    if (byte == 0x18 || byte == 0x1a) {
        if (terminal->parser.state == TERM_PARSER_STRING_APC)
            terminal_discard_image_chunks(terminal);
        terminal_break_grapheme(terminal);
        terminal->parser.state = TERM_PARSER_GROUND;
        terminal->parser.string_length = 0;
        if (terminal->sixel_active) {
            terminal->sixel_active = false;
            sixel_decoder_finish(&terminal->sixel_decoder, NULL, NULL);
        }
        return;
    }
    if (byte == 0x1b) {
        terminal->parser.string_state = terminal->parser.state;
        terminal->parser.state = TERM_PARSER_STRING_ESC;
        return;
    }
    if (byte == 0x07 && terminal->parser.state == TERM_PARSER_STRING_OSC) {
        terminal->parser.string_bel_terminated = true;
        parser_finish_string(terminal);
        return;
    }
    parser_append_string_byte(terminal, byte);
}

void terminal_parser_byte(TermTerminal *terminal, uint8_t byte)
{
    if (parser_is_string_state(terminal->parser.state)) {
        parser_string_byte(terminal, byte);
        return;
    }

    if (terminal->parser.state == TERM_PARSER_STRING_ESC) {
        if (byte == '\\') {
            parser_finish_string(terminal);
        } else if (byte == 0x1b) {
            /* Remain in the string-escape state. */
        } else {
            terminal->parser.state = terminal->parser.string_state;
            parser_string_byte(terminal, byte);
        }
        return;
    }

    if (terminal->parser.state == TERM_PARSER_ESCAPE) {
        if (byte < 0x20) {
            parser_control(terminal, byte);
            return;
        }
        if (byte >= 0x20 && byte <= 0x2f) {
            parser_intermediate(terminal, byte);
            terminal->parser.state = TERM_PARSER_ESCAPE_INTERMEDIATE;
            return;
        }
        parser_escape_final(terminal, byte);
        return;
    }

    if (terminal->parser.state == TERM_PARSER_ESCAPE_INTERMEDIATE) {
        if (byte < 0x20) {
            /* ECMA-48 5.4: control characters inside a sequence are
               executed without disturbing it — resetting the collected
               intermediates here would corrupt the sequence's meaning */
            parser_control(terminal, byte);
            return;
        }
        if (byte >= 0x20 && byte <= 0x2f) {
            parser_intermediate(terminal, byte);
            return;
        }
        parser_escape_final(terminal, byte);
        return;
    }

    if (terminal->parser.state == TERM_PARSER_CSI) {
        if (byte < 0x20) {
            parser_control(terminal, byte);
            return;
        }
        if (byte >= '0' && byte <= '9') {
            parser_param_digit(terminal, (uint8_t)(byte - '0'));
            return;
        }
        if (byte == ';') {
            parser_param_separator(terminal);
            return;
        }
        if (byte == ':') {
            parser_subparam_separator(terminal);
            return;
        }
        if (byte == '?' || byte == '>' || byte == '<' || byte == '=' || byte == '!') {
            parser_private_marker(terminal, byte);
            return;
        }
        if (byte >= 0x20 && byte <= 0x2f) {
            parser_intermediate(terminal, byte);
            return;
        }
        if (byte >= 0x40 && byte <= 0x7e) {
            parser_execute_csi(terminal, byte);
            return;
        }
        terminal->parser.malformed = true;
        return;
    }

    if (byte < 0x20 || byte == 0x1b) {
        parser_control(terminal, byte);
        return;
    }
    if (byte == 0x7f) {
        terminal_break_grapheme(terminal);
        return;
    }

    if (byte < 0x80 && terminal->parser.utf8.needed == 0) {
        terminal_put_scalar(terminal, byte);
        return;
    }

    uint32_t scalar = 0;
    TermUtf8Result result = term_utf8_feed(&terminal->parser.utf8, byte, &scalar);
    if (result == TERM_UTF8_SCALAR || result == TERM_UTF8_INVALID) {
        terminal_put_scalar(terminal, scalar);
    }
}
