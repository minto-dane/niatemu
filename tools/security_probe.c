/* security probe: feed a payload file to the terminal core and print
   response bytes (what would go back to the application) as hex,
   followed by invariant status. Used by tests/security_reflection_test.py */
#include "core/term.h"
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    FILE *f = fopen(argv[1], "rb");
    if (f == NULL) return 2;
    TermConfig config = { .columns = 80, .rows = 24, .max_columns = 160, .max_rows = 80, .scrollback_lines = 200 };
    TermError error = TERM_ERROR_NONE;
    TermTerminal *terminal = term_new(&config, &error);
    if (terminal == NULL) return 2;

    uint8_t buffer[4096];
    size_t length;
    while ((length = fread(buffer, 1, sizeof(buffer), f)) != 0) {
        term_write(terminal, buffer, length);
    }
    fclose(f);

    uint8_t output[8192];
    size_t out_length = term_take_output(terminal, output, sizeof(output));
    for (size_t i = 0; i < out_length; i++) printf("%02x", output[i]);
    printf("\ninvariants=%d\n", term_validate_invariants(terminal));
    term_free(terminal);
    return 0;
}
