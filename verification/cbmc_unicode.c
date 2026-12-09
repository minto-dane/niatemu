#include "core/unicode.h"

#include <stdint.h>

static uint32_t canonical_scalar(uint32_t scalar)
{
    if (scalar > 0x10ffffu || (scalar >= 0xd800u && scalar <= 0xdfffu)) {
        return 0xfffdu;
    }
    return scalar;
}

static void prove_encode_decode_roundtrip(void)
{
    uint32_t input;
    uint8_t bytes[4];
    size_t length = term_utf8_encode(input, bytes);
    __CPROVER_assert(length >= 1u && length <= 4u, "UTF-8 length is bounded");

    TermUtf8Decoder decoder;
    term_utf8_reset(&decoder);
    uint32_t decoded = 0;
    TermUtf8Result result = TERM_UTF8_INCOMPLETE;
    __CPROVER_assume(length >= 1u && length <= 4u);
    for (size_t i = 0; i < 4u; i++) {
        if (i < length) {
            result = term_utf8_feed(&decoder, bytes[i], &decoded);
            if (i + 1u < length) {
                __CPROVER_assert(result == TERM_UTF8_INCOMPLETE, "prefix remains incomplete");
            }
        }
    }
    __CPROVER_assert(result == TERM_UTF8_SCALAR, "encoded sequence decodes as one scalar");
    __CPROVER_assert(decoded == canonical_scalar(input), "canonical scalar round-trips");
    __CPROVER_assert(decoder.scalar == 0u && decoder.minimum == 0u && decoder.needed == 0u,
                     "decoder resets after a complete scalar");
}

static void prove_decoder_output_range(void)
{
    TermUtf8Decoder decoder;
    term_utf8_reset(&decoder);
    for (unsigned i = 0; i < 5u; i++) {
        uint8_t byte;
        uint32_t scalar = 0;
        TermUtf8Result result = term_utf8_feed(&decoder, byte, &scalar);
        if (result != TERM_UTF8_INCOMPLETE) {
            __CPROVER_assert(scalar <= 0x10ffffu, "decoded scalar is within Unicode range");
            __CPROVER_assert(!(scalar >= 0xd800u && scalar <= 0xdfffu), "decoded scalar is not a surrogate");
        }
    }
}

int main(void)
{
    prove_encode_decode_roundtrip();
    prove_decoder_output_range();
    return 0;
}
