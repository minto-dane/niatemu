/* CBMC harness: prove memory safety of the full terminal core under
   arbitrary attacker-controlled byte streams. Every possible input of
   INPUT_LEN bytes is explored exhaustively (including all escape/control
   sequences that fit), with grid dimensions at the small end of the
   supported range to keep the model tractable while still exercising
   wrapping, scrolling, and scrollback. */
#include "core/term.h"

#include <stdint.h>
#include <stddef.h>

#define INPUT_LEN 5u

int main(void)
{
    TermConfig config = {
        .columns = 8,
        .rows = 4,
        .max_columns = 8,
        .max_rows = 4,
        .scrollback_lines = 4,
        .ambiguous_width_wide = false,
    };
    TermError error = TERM_ERROR_NONE;
    TermTerminal *terminal = term_new(&config, &error);
    __CPROVER_assert(terminal != NULL, "terminal creation succeeds");

    uint8_t input[INPUT_LEN];
    /* nondeterministic attacker-controlled bytes, unconstrained */
    size_t consumed = term_write(terminal, input, INPUT_LEN);
    __CPROVER_assert(consumed <= INPUT_LEN, "write consumption is bounded");

    /* a resize immediately after arbitrary input exercises reflow over
       attacker-shaped grid content */
    uint16_t new_columns;
    uint16_t new_rows;
    __CPROVER_assume(new_columns >= 1u && new_columns <= 8u);
    __CPROVER_assume(new_rows >= 1u && new_rows <= 4u);
    (void)term_resize(terminal, new_columns, new_rows);
    (void)term_write(terminal, input, INPUT_LEN);

    term_free(terminal);
    return 0;
}
