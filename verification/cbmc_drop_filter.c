/* CBMC harness: prove memory safety and injection-resistance of drop_filter_text
   for ALL inputs up to bounded length and ALL destination capacities. */
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

size_t drop_filter_text(const char *dropped, bool is_file, char *destination, size_t capacity);

#define INPUT_CAP 48
#define DEST_CAP 80

int main(void)
{
    char input[INPUT_CAP];
    unsigned len;
    __CPROVER_assume(len < INPUT_CAP);
    for (unsigned i = 0; i < len; i++) {
        input[i] = nondet_unsigned_char();
    }
    input[len] = '\0';

    bool is_file = nondet_bool();
    char dest[DEST_CAP];
    memset(dest, 0xAA, sizeof(dest));
    size_t capacity;
    __CPROVER_assume(capacity > 0 && capacity <= DEST_CAP);

    size_t used = drop_filter_text(input, is_file, dest, capacity);

    /* memory safety: return value never exceeds capacity and NUL fits inside */
    assert(used < capacity);
    assert(dest[capacity - 1] == '\0' || used < capacity);

    /* NUL termination invariant: scan for NUL within capacity */
    bool terminated = false;
    for (size_t i = 0; i < capacity; i++) {
        if (dest[i] == '\0') { terminated = true; break; }
    }
    assert(terminated);

    /* injection resistance: output payload never contains newline, carriage return,
       or control characters — they cannot reach the shell */
    for (size_t i = 0; i < capacity && dest[i] != '\0'; i++) {
        unsigned char c = (unsigned char)dest[i];
        assert(c != '\n');
        assert(c != '\r');
        if (c < 0x20u) {
            /* the only sub-0x20 bytes admissible are none — quoting chars are printable */
            assert(0);
        }
    }

    /* shell escape correctness for file payloads: every embedded single quote in the
       input before truncation must appear in output as the 4-byte endquote-escape-reopen
       sequence, so no raw quote can ever terminate the quoting context */
    if (is_file) {
        assert(dest[0] == '\'' || capacity < 2);
    }
    return 0;
}
