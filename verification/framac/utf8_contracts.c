/* Frama-C/WP verification harness for the UTF-8 decoder.
 *
 * Complementary to the Coq bit-level proof and the CBMC bounded model
 * checking: WP proves the ABSENCE OF RUNTIME ERRORS (invalid memory
 * accesses, integer overflow, division by zero) for ALL inputs of the
 * affected types — there is no depth bound here, the proof is
 * independent of execution length. RTE inserts the memory-safety and
 * arithmetic assertions; WP discharges them with its built-in provers.
 *
 * Run: frama-c -wp -wp-rte verification/framac/utf8_contracts.c \
 *        -cpp-extra-args="-I src" -wp-prover native:coq,alt-ergo
 */
#include "core/unicode.h"
#include "core/unicode.c"

/*@ requires \valid(decoder);
    requires \valid(scalar_out);
    requires decoder->needed <= 3;
    assigns decoder->scalar, decoder->minimum, decoder->needed, *scalar_out;
    ensures \result == TERM_UTF8_INCOMPLETE || \result == TERM_UTF8_SCALAR ||
            \result == TERM_UTF8_INVALID;
    ensures decoder->needed <= 3;
    ensures decoder->scalar <= 0x10ffffu;
 */
TermUtf8Result framac_feed(TermUtf8Decoder *decoder, uint8_t byte, uint32_t *scalar_out)
{
    return term_utf8_feed(decoder, byte, scalar_out);
}
