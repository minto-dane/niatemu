#include "core/unicode.h"

#ifndef TERM_CBMC_MINIMAL
#include <utf8proc.h>
#endif

#ifndef TERM_CBMC_MINIMAL
/* Ambiguous-width ranges are derived from Unicode EastAsianWidth-14.0.0.
   Unicode license: licenses/unicode-license.txt. */
static bool ambiguous_width(uint32_t scalar)
{
    static const uint32_t ranges[][2] = {
        {0x00a1u, 0x00a1u},
        {0x00a4u, 0x00a4u},
        {0x00a7u, 0x00a8u},
        {0x00aau, 0x00aau},
        {0x00adu, 0x00aeu},
        {0x00b0u, 0x00b4u},
        {0x00b6u, 0x00bau},
        {0x00bcu, 0x00bfu},
        {0x00c6u, 0x00c6u},
        {0x00d0u, 0x00d0u},
        {0x00d7u, 0x00d8u},
        {0x00deu, 0x00e1u},
        {0x00e6u, 0x00e6u},
        {0x00e8u, 0x00eau},
        {0x00ecu, 0x00edu},
        {0x00f0u, 0x00f0u},
        {0x00f2u, 0x00f3u},
        {0x00f7u, 0x00fau},
        {0x00fcu, 0x00fcu},
        {0x00feu, 0x00feu},
        {0x0101u, 0x0101u},
        {0x0111u, 0x0111u},
        {0x0113u, 0x0113u},
        {0x011bu, 0x011bu},
        {0x0126u, 0x0127u},
        {0x012bu, 0x012bu},
        {0x0131u, 0x0133u},
        {0x0138u, 0x0138u},
        {0x013fu, 0x0142u},
        {0x0144u, 0x0144u},
        {0x0148u, 0x014bu},
        {0x014du, 0x014du},
        {0x0152u, 0x0153u},
        {0x0166u, 0x0167u},
        {0x016bu, 0x016bu},
        {0x01ceu, 0x01ceu},
        {0x01d0u, 0x01d0u},
        {0x01d2u, 0x01d2u},
        {0x01d4u, 0x01d4u},
        {0x01d6u, 0x01d6u},
        {0x01d8u, 0x01d8u},
        {0x01dau, 0x01dau},
        {0x01dcu, 0x01dcu},
        {0x0251u, 0x0251u},
        {0x0261u, 0x0261u},
        {0x02c4u, 0x02c4u},
        {0x02c7u, 0x02c7u},
        {0x02c9u, 0x02cbu},
        {0x02cdu, 0x02cdu},
        {0x02d0u, 0x02d0u},
        {0x02d8u, 0x02dbu},
        {0x02ddu, 0x02ddu},
        {0x02dfu, 0x02dfu},
        {0x0300u, 0x036fu},
        {0x0391u, 0x03a1u},
        {0x03a3u, 0x03a9u},
        {0x03b1u, 0x03c1u},
        {0x03c3u, 0x03c9u},
        {0x0401u, 0x0401u},
        {0x0410u, 0x044fu},
        {0x0451u, 0x0451u},
        {0x2010u, 0x2010u},
        {0x2013u, 0x2016u},
        {0x2018u, 0x2019u},
        {0x201cu, 0x201du},
        {0x2020u, 0x2022u},
        {0x2024u, 0x2027u},
        {0x2030u, 0x2030u},
        {0x2032u, 0x2033u},
        {0x2035u, 0x2035u},
        {0x203bu, 0x203bu},
        {0x203eu, 0x203eu},
        {0x2074u, 0x2074u},
        {0x207fu, 0x207fu},
        {0x2081u, 0x2084u},
        {0x20acu, 0x20acu},
        {0x2103u, 0x2103u},
        {0x2105u, 0x2105u},
        {0x2109u, 0x2109u},
        {0x2113u, 0x2113u},
        {0x2116u, 0x2116u},
        {0x2121u, 0x2122u},
        {0x2126u, 0x2126u},
        {0x212bu, 0x212bu},
        {0x2153u, 0x2154u},
        {0x215bu, 0x215eu},
        {0x2160u, 0x216bu},
        {0x2170u, 0x2179u},
        {0x2189u, 0x2189u},
        {0x2190u, 0x2199u},
        {0x21b8u, 0x21b9u},
        {0x21d2u, 0x21d2u},
        {0x21d4u, 0x21d4u},
        {0x21e7u, 0x21e7u},
        {0x2200u, 0x2200u},
        {0x2202u, 0x2203u},
        {0x2207u, 0x2208u},
        {0x220bu, 0x220bu},
        {0x220fu, 0x220fu},
        {0x2211u, 0x2211u},
        {0x2215u, 0x2215u},
        {0x221au, 0x221au},
        {0x221du, 0x2220u},
        {0x2223u, 0x2223u},
        {0x2225u, 0x2225u},
        {0x2227u, 0x222cu},
        {0x222eu, 0x222eu},
        {0x2234u, 0x2237u},
        {0x223cu, 0x223du},
        {0x2248u, 0x2248u},
        {0x224cu, 0x224cu},
        {0x2252u, 0x2252u},
        {0x2260u, 0x2261u},
        {0x2264u, 0x2267u},
        {0x226au, 0x226bu},
        {0x226eu, 0x226fu},
        {0x2282u, 0x2283u},
        {0x2286u, 0x2287u},
        {0x2295u, 0x2295u},
        {0x2299u, 0x2299u},
        {0x22a5u, 0x22a5u},
        {0x22bfu, 0x22bfu},
        {0x2312u, 0x2312u},
        {0x2460u, 0x24e9u},
        {0x24ebu, 0x254bu},
        {0x2550u, 0x2573u},
        {0x2580u, 0x258fu},
        {0x2592u, 0x2595u},
        {0x25a0u, 0x25a1u},
        {0x25a3u, 0x25a9u},
        {0x25b2u, 0x25b3u},
        {0x25b6u, 0x25b7u},
        {0x25bcu, 0x25bdu},
        {0x25c0u, 0x25c1u},
        {0x25c6u, 0x25c8u},
        {0x25cbu, 0x25cbu},
        {0x25ceu, 0x25d1u},
        {0x25e2u, 0x25e5u},
        {0x25efu, 0x25efu},
        {0x2605u, 0x2606u},
        {0x2609u, 0x2609u},
        {0x260eu, 0x260fu},
        {0x261cu, 0x261cu},
        {0x261eu, 0x261eu},
        {0x2640u, 0x2640u},
        {0x2642u, 0x2642u},
        {0x2660u, 0x2661u},
        {0x2663u, 0x2665u},
        {0x2667u, 0x266au},
        {0x266cu, 0x266du},
        {0x266fu, 0x266fu},
        {0x269eu, 0x269fu},
        {0x26bfu, 0x26bfu},
        {0x26c6u, 0x26cdu},
        {0x26cfu, 0x26d3u},
        {0x26d5u, 0x26e1u},
        {0x26e3u, 0x26e3u},
        {0x26e8u, 0x26e9u},
        {0x26ebu, 0x26f1u},
        {0x26f4u, 0x26f4u},
        {0x26f6u, 0x26f9u},
        {0x26fbu, 0x26fcu},
        {0x26feu, 0x26ffu},
        {0x273du, 0x273du},
        {0x2776u, 0x277fu},
        {0x2b56u, 0x2b59u},
        {0x3248u, 0x324fu},
        {0xe000u, 0xf8ffu},
        {0xfe00u, 0xfe0fu},
        {0xfffdu, 0xfffdu},
        {0x1f100u, 0x1f10au},
        {0x1f110u, 0x1f12du},
        {0x1f130u, 0x1f169u},
        {0x1f170u, 0x1f18du},
        {0x1f18fu, 0x1f190u},
        {0x1f19bu, 0x1f1acu},
        {0xe0100u, 0xe01efu},
        {0xf0000u, 0xffffdu},
        {0x100000u, 0x10fffdu},
    };
    unsigned low = 0;
    unsigned high = sizeof(ranges) / sizeof(ranges[0]);
    while (low < high) {
        unsigned middle = low + (high - low) / 2u;
        if (scalar < ranges[middle][0]) high = middle;
        else if (scalar > ranges[middle][1]) low = middle + 1u;
        else return true;
    }
    return false;
}

bool term_unicode_ambiguous_width(uint32_t scalar)
{
    return ambiguous_width(scalar);
}

#endif

/*@ requires \valid(decoder);
    assigns decoder->scalar, decoder->minimum, decoder->needed;
    ensures decoder->scalar == 0 && decoder->minimum == 0 && decoder->needed == 0;
 */
void term_utf8_reset(TermUtf8Decoder *decoder)
{
    decoder->scalar = 0;
    decoder->minimum = 0;
    decoder->needed = 0;
}

/*@ assigns \nothing;
    ensures \result == ((byte & 0xc0u) == 0x80u);
 */
static bool is_continuation(uint8_t byte)
{
    return (byte & 0xc0u) == 0x80u;
}

/*@ requires \valid(decoder) && \valid(scalar_out);
    requires decoder->needed <= 3;
    requires decoder->needed == 3 ==> decoder->scalar < 8u;
    requires decoder->needed == 2 ==> decoder->scalar < 512u;
    requires decoder->needed == 1 ==> decoder->scalar < 32768u;
    requires decoder->needed == 0 ==> decoder->scalar < 0x200000u;
    assigns decoder->scalar, decoder->minimum, decoder->needed, *scalar_out;
    ensures \result == TERM_UTF8_INCOMPLETE || \result == TERM_UTF8_SCALAR ||
            \result == TERM_UTF8_INVALID;
    ensures decoder->needed <= 3;
    ensures decoder->needed == 3 ==> decoder->scalar < 8u;
    ensures decoder->needed == 2 ==> decoder->scalar < 512u;
    ensures decoder->needed == 1 ==> decoder->scalar < 32768u;
    ensures decoder->needed == 0 ==> decoder->scalar < 0x200000u;
 */
TermUtf8Result term_utf8_feed(TermUtf8Decoder *decoder, uint8_t byte, uint32_t *scalar_out)
{
    if (byte < 0x80u) {
        if (decoder->needed != 0) {
            term_utf8_reset(decoder);
            *scalar_out = 0xfffdu;
            return TERM_UTF8_INVALID;
        }
        *scalar_out = byte;
        return TERM_UTF8_SCALAR;
    }

    if (decoder->needed == 0) {
        if (byte >= 0xc2u && byte <= 0xdfu) {
            decoder->scalar = byte & 0x1fu;
            decoder->minimum = 0x80u;
            decoder->needed = 1;
            return TERM_UTF8_INCOMPLETE;
        }
        if (byte >= 0xe0u && byte <= 0xefu) {
            decoder->scalar = byte & 0x0fu;
            decoder->minimum = 0x800u;
            decoder->needed = 2;
            return TERM_UTF8_INCOMPLETE;
        }
        if (byte >= 0xf0u && byte <= 0xf4u) {
            decoder->scalar = byte & 0x07u;
            decoder->minimum = 0x10000u;
            decoder->needed = 3;
            return TERM_UTF8_INCOMPLETE;
        }
        *scalar_out = 0xfffdu;
        return TERM_UTF8_INVALID;
    }

    if (!is_continuation(byte)) {
        term_utf8_reset(decoder);
        *scalar_out = 0xfffdu;
        return TERM_UTF8_INVALID;
    }

    decoder->scalar = (decoder->scalar << 6) | (uint32_t)(byte & 0x3fu);
    decoder->needed--;
    if (decoder->needed != 0) {
        return TERM_UTF8_INCOMPLETE;
    }

    uint32_t scalar = decoder->scalar;
    uint32_t minimum = decoder->minimum;
    term_utf8_reset(decoder);

    bool invalid = scalar < minimum || scalar > 0x10ffffu || (scalar >= 0xd800u && scalar <= 0xdfffu);
    *scalar_out = invalid ? 0xfffdu : scalar;
    return invalid ? TERM_UTF8_INVALID : TERM_UTF8_SCALAR;
}

#ifndef TERM_CBMC_MINIMAL
int term_unicode_width(uint32_t scalar)
{
    if (scalar >= 0x20u && scalar < 0x7fu) {
        return 1;
    }
    if (scalar > 0x10ffffu || (scalar >= 0xd800u && scalar <= 0xdfffu)) {
        return 1;
    }
    return utf8proc_charwidth((utf8proc_int32_t)scalar);
}

#endif

/*@ requires \valid(destination + (0 .. 3));
    assigns destination[0 .. 3];
    ensures 1 <= \result <= 4;
 */
size_t term_utf8_encode(uint32_t scalar, uint8_t destination[4])
{
    if (scalar > 0x10ffffu || (scalar >= 0xd800u && scalar <= 0xdfffu)) {
        scalar = 0xfffdu;
    }
    if (scalar < 0x80u) {
        destination[0] = (uint8_t)scalar;
        return 1;
    }
    if (scalar < 0x800u) {
        destination[0] = (uint8_t)(0xc0u | (scalar >> 6));
        destination[1] = (uint8_t)(0x80u | (scalar & 0x3fu));
        return 2;
    }
    if (scalar < 0x10000u) {
        destination[0] = (uint8_t)(0xe0u | (scalar >> 12));
        destination[1] = (uint8_t)(0x80u | ((scalar >> 6) & 0x3fu));
        destination[2] = (uint8_t)(0x80u | (scalar & 0x3fu));
        return 3;
    }
    destination[0] = (uint8_t)(0xf0u | (scalar >> 18));
    destination[1] = (uint8_t)(0x80u | ((scalar >> 12) & 0x3fu));
    destination[2] = (uint8_t)(0x80u | ((scalar >> 6) & 0x3fu));
    destination[3] = (uint8_t)(0x80u | (scalar & 0x3fu));
    return 4;
}
