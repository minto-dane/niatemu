#include "core/core_internal.h"

static void parser_reset_collect(TermTerminal *terminal)
{
    terminal->parser.param_count = 0;
    terminal->parser.param_active = false;
    terminal->parser.private_marker = false;
    terminal->parser.collect_intermediate = false;
    terminal->parser.intermediate_count = 0;
    for (unsigned i = 0; i < TERM_MAX_PARAMS; i++) {
        terminal->parser.params[i] = 0;
    }
}

static void parser_enter(TermTerminal *terminal, TermParserState state)
{
    terminal->parser.state = state;
    if (state == TERM_PARSER_CSI) {
        parser_reset_collect(terminal);
    }
}

static void parser_param_digit(TermTerminal *terminal, uint8_t digit)
{
    if (terminal->parser.param_count == 0) {
        terminal->parser.param_count = 1;
    }
    unsigned index = terminal->parser.param_count - 1;
    if (index < TERM_MAX_PARAMS) {
        uint32_t value = (uint32_t)terminal->parser.params[index] * 10u + digit;
        terminal->parser.params[index] = value > UINT16_MAX ? UINT16_MAX : (uint16_t)value;
    }
    terminal->parser.param_active = true;
}

static void parser_param_separator(TermTerminal *terminal)
{
    if (terminal->parser.param_count == 0) {
        terminal->parser.param_count = 1;
    }
    if (terminal->parser.param_count < TERM_MAX_PARAMS) {
        terminal->parser.param_count++;
    }
    terminal->parser.param_active = false;
}

static void parser_execute_csi(TermTerminal *terminal, uint8_t final)
{
    terminal_execute_csi(terminal, final);
    terminal->parser.state = TERM_PARSER_GROUND;
}

static void parser_escape_final(TermTerminal *terminal, uint8_t byte)
{
    switch (byte) {
    case '[':
        parser_enter(terminal, TERM_PARSER_CSI);
        return;
    case ']':
        terminal->parser.state = TERM_PARSER_OSC;
        return;
    case '7':
        terminal_save_cursor(terminal);
        break;
    case '8':
        terminal_restore_cursor(terminal);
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
    case 'c':
        terminal_soft_reset(terminal);
        for (uint16_t row = 0; row < terminal->rows; row++) {
            terminal_clear_row(terminal, row);
        }
        terminal->events |= TERM_EVENT_SCREEN_CHANGED;
        break;
    case '(':
    case ')':
    case '#':
        terminal->parser.state = TERM_PARSER_SKIP;
        return;
    default:
        break;
    }
    terminal->parser.state = TERM_PARSER_GROUND;
}

static void parser_control(TermTerminal *terminal, uint8_t byte)
{
    term_utf8_reset(&terminal->parser.utf8);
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
    case 0x1b:
        terminal->parser.state = TERM_PARSER_ESCAPE;
        break;
    default:
        break;
    }
}

void terminal_parser_byte(TermTerminal *terminal, uint8_t byte)
{
    if (terminal->parser.state == TERM_PARSER_OSC) {
        if (byte == 0x07) {
            terminal->parser.state = TERM_PARSER_GROUND;
        } else if (byte == 0x1b) {
            terminal->parser.state = TERM_PARSER_OSC_ESC;
        }
        return;
    }

    if (terminal->parser.state == TERM_PARSER_OSC_ESC) {
        terminal->parser.state = byte == '\\' ? TERM_PARSER_GROUND : TERM_PARSER_OSC;
        return;
    }

    if (terminal->parser.state == TERM_PARSER_ESCAPE) {
        if (byte < 0x20) {
            parser_control(terminal, byte);
            return;
        }
        parser_escape_final(terminal, byte);
        return;
    }

    if (terminal->parser.state == TERM_PARSER_SKIP) {
        terminal->parser.state = TERM_PARSER_GROUND;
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
        if (byte == '?') {
            terminal->parser.private_marker = true;
            return;
        }
        if (byte >= 0x20 && byte <= 0x2f) {
            if (terminal->parser.intermediate_count < sizeof(terminal->parser.intermediate)) {
                terminal->parser.intermediate[terminal->parser.intermediate_count++] = byte;
            }
            terminal->parser.collect_intermediate = true;
            return;
        }
        if (byte >= 0x40 && byte <= 0x7e) {
            parser_execute_csi(terminal, byte);
            return;
        }
        terminal->parser.state = TERM_PARSER_GROUND;
        return;
    }

    if (byte < 0x20 || byte == 0x1b) {
        parser_control(terminal, byte);
        return;
    }
    if (byte == 0x7f) {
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
