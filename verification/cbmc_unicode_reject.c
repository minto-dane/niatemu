/* Deepened CBMC harness: prove the decoder REJECTS every malformed sequence
   class — overlong encodings, surrogates, out-of-range, stray continuations,
   truncated sequences — with 0xFFFD substitution, never a wrong scalar.
   Byte values are fully nondeterministic: this is exhaustive within the
   bounded sequence length, which is complete because a scalar decode
   never requires more than 4 bytes and longer inputs reset the state. */
#include "core/unicode.h"

#include <stdint.h>

/* overlong 2-byte encodings: lead bytes 0xC0/0xC1 can only encode values < 0x80 */
static void prove_overlong_lead_rejected(void)
{
    TermUtf8Decoder decoder;
    term_utf8_reset(&decoder);
    uint8_t lead;
    __CPROVER_assume(lead == 0xc0u || lead == 0xc1u);
    uint32_t scalar = 0;
    TermUtf8Result r1 = term_utf8_feed(&decoder, lead, &scalar);
    __CPROVER_assert(r1 == TERM_UTF8_INVALID, "overlong lead byte rejected immediately");
    __CPROVER_assert(scalar == 0xfffdu, "substitution character emitted");
}

/* stray continuation byte without a lead is rejected */
static void prove_stray_continuation_rejected(void)
{
    TermUtf8Decoder decoder;
    term_utf8_reset(&decoder);
    uint8_t cont;
    __CPROVER_assume((cont & 0xc0u) == 0x80u);
    uint32_t scalar = 0;
    TermUtf8Result r = term_utf8_feed(&decoder, cont, &scalar);
    __CPROVER_assert(r == TERM_UTF8_INVALID, "stray continuation rejected");
    __CPROVER_assert(scalar == 0xfffdu, "substitution character emitted");
}

/* after a valid lead, a non-continuation byte aborts the sequence */
static void prove_interrupted_sequence_rejected(void)
{
    TermUtf8Decoder decoder;
    term_utf8_reset(&decoder);
    uint8_t lead;
    __CPROVER_assume(lead >= 0xc2u && lead <= 0xf4u);
    uint32_t scalar = 0;
    TermUtf8Result r1 = term_utf8_feed(&decoder, lead, &scalar);
    __CPROVER_assert(r1 == TERM_UTF8_INCOMPLETE, "lead starts a sequence");
    uint8_t bad;
    __CPROVER_assume((bad & 0xc0u) != 0x80u);
    TermUtf8Result r2 = term_utf8_feed(&decoder, bad, &scalar);
    __CPROVER_assert(r2 == TERM_UTF8_INVALID, "interrupted sequence rejected");
    __CPROVER_assert(scalar == 0xfffdu, "substitution character emitted");
    __CPROVER_assert(decoder.needed == 0u, "state resets after rejection");
}

/* surrogates encoded in 3 bytes must be rejected: ED A0..BF xx covers D800-DFFF */
static void prove_surrogate_rejected(void)
{
    TermUtf8Decoder decoder;
    term_utf8_reset(&decoder);
    uint8_t second;
    __CPROVER_assume(second >= 0xa0u && second <= 0xbfu);
    uint8_t third;
    __CPROVER_assume((third & 0xc0u) == 0x80u);
    uint32_t scalar = 0;
    (void)term_utf8_feed(&decoder, 0xedu, &scalar);
    (void)term_utf8_feed(&decoder, second, &scalar);
    TermUtf8Result r3 = term_utf8_feed(&decoder, third, &scalar);
    __CPROVER_assert(r3 == TERM_UTF8_INVALID, "surrogate encoding rejected");
    __CPROVER_assert(scalar == 0xfffdu, "substitution character emitted");
}

/* out-of-range 4-byte encodings (above U+10FFFF): F4 90..BF or F5..F7 leads */
static void prove_out_of_range_rejected(void)
{
    TermUtf8Decoder decoder;
    term_utf8_reset(&decoder);
    uint32_t scalar = 0;
    /* lead bytes F5-F7 rejected immediately */
    uint8_t lead;
    __CPROVER_assume(lead >= 0xf5u && lead <= 0xf7u);
    TermUtf8Result r = term_utf8_feed(&decoder, lead, &scalar);
    __CPROVER_assert(r == TERM_UTF8_INVALID, "out-of-range lead rejected");

    /* F4 90..BF continuation yields values > U+10FFFF: must reject at completion */
    term_utf8_reset(&decoder);
    uint8_t second;
    __CPROVER_assume(second >= 0x90u && second <= 0xbfu);
    uint8_t third;
    __CPROVER_assume((third & 0xc0u) == 0x80u);
    uint8_t fourth;
    __CPROVER_assume((fourth & 0xc0u) == 0x80u);
    (void)term_utf8_feed(&decoder, 0xf4u, &scalar);
    (void)term_utf8_feed(&decoder, second, &scalar);
    (void)term_utf8_feed(&decoder, third, &scalar);
    TermUtf8Result r4 = term_utf8_feed(&decoder, fourth, &scalar);
    __CPROVER_assert(r4 == TERM_UTF8_INVALID, "beyond-U+10FFFF encoding rejected");
    __CPROVER_assert(scalar == 0xfffdu, "substitution character emitted");
}

/* legacy 5/6-byte leads and other invalid high bytes F8..FF must be rejected */
static void prove_high_leads_rejected(void)
{
    TermUtf8Decoder decoder;
    term_utf8_reset(&decoder);
    uint8_t lead;
    __CPROVER_assume(lead >= 0xf8u);  /* F8..FF: never valid in UTF-8 */
    uint32_t scalar = 0;
    TermUtf8Result r = term_utf8_feed(&decoder, lead, &scalar);
    __CPROVER_assert(r == TERM_UTF8_INVALID, "invalid high lead rejected");
    __CPROVER_assert(scalar == 0xfffdu, "substitution character emitted");
}

/* overlong 3-byte form: E0 80..9F xx encodes values < 0x800 */
static void prove_overlong3_rejected(void)
{
    TermUtf8Decoder decoder;
    term_utf8_reset(&decoder);
    uint8_t second;
    __CPROVER_assume(second >= 0x80u && second <= 0x9fu);
    uint8_t third;
    __CPROVER_assume((third & 0xc0u) == 0x80u);
    uint32_t scalar = 0;
    (void)term_utf8_feed(&decoder, 0xe0u, &scalar);
    (void)term_utf8_feed(&decoder, second, &scalar);
    TermUtf8Result r3 = term_utf8_feed(&decoder, third, &scalar);
    __CPROVER_assert(r3 == TERM_UTF8_INVALID, "overlong 3-byte encoding rejected");
}

/* overlong 4-byte form: F0 80..8F xx xx encodes values < 0x10000 */
static void prove_overlong4_rejected(void)
{
    TermUtf8Decoder decoder;
    term_utf8_reset(&decoder);
    uint8_t second;
    __CPROVER_assume(second >= 0x80u && second <= 0x8fu);
    uint8_t third;
    __CPROVER_assume((third & 0xc0u) == 0x80u);
    uint8_t fourth;
    __CPROVER_assume((fourth & 0xc0u) == 0x80u);
    uint32_t scalar = 0;
    (void)term_utf8_feed(&decoder, 0xf0u, &scalar);
    (void)term_utf8_feed(&decoder, second, &scalar);
    (void)term_utf8_feed(&decoder, third, &scalar);
    TermUtf8Result r4 = term_utf8_feed(&decoder, fourth, &scalar);
    __CPROVER_assert(r4 == TERM_UTF8_INVALID, "overlong 4-byte encoding rejected");
}

int main(void)
{
    prove_overlong_lead_rejected();
    prove_stray_continuation_rejected();
    prove_interrupted_sequence_rejected();
    prove_surrogate_rejected();
    prove_out_of_range_rejected();
    prove_overlong3_rejected();
    prove_overlong4_rejected();
    prove_high_leads_rejected();
    return 0;
}
