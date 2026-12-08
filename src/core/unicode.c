#include "core/unicode.h"

void term_utf8_reset(TermUtf8Decoder *decoder)
{
    decoder->scalar = 0;
    decoder->minimum = 0;
    decoder->needed = 0;
}

static bool is_continuation(uint8_t byte)
{
    return (byte & 0xc0u) == 0x80u;
}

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

static bool in_ranges(uint32_t scalar, const uint32_t ranges[][2], unsigned count)
{
    unsigned low = 0;
    unsigned high = count;
    while (low < high) {
        unsigned middle = low + (high - low) / 2u;
        if (scalar < ranges[middle][0]) {
            high = middle;
        } else if (scalar > ranges[middle][1]) {
            low = middle + 1u;
        } else {
            return true;
        }
    }
    return false;
}

int term_unicode_width(uint32_t scalar)
{
    static const uint32_t zero_width[][2] = {
        {0x0300, 0x036f}, {0x0483, 0x0489}, {0x0591, 0x05bd},
        {0x0610, 0x061a}, {0x064b, 0x065f}, {0x0670, 0x0670},
        {0x06d6, 0x06dc}, {0x0711, 0x0711}, {0x0730, 0x074a},
        {0x07a6, 0x07b0}, {0x07eb, 0x07f3}, {0x0816, 0x0819},
        {0x081b, 0x0823}, {0x0825, 0x0827}, {0x0829, 0x082d},
        {0x0859, 0x085b}, {0x08e3, 0x0902}, {0x093a, 0x093a},
        {0x093c, 0x093c}, {0x0941, 0x0948}, {0x094d, 0x094d},
        {0x0951, 0x0957}, {0x0962, 0x0963}, {0x0981, 0x0981},
        {0x09bc, 0x09bc}, {0x09c1, 0x09c4}, {0x09cd, 0x09cd},
        {0x09e2, 0x09e3}, {0x0a01, 0x0a02}, {0x0a3c, 0x0a3c},
        {0x0a41, 0x0a42}, {0x0a47, 0x0a48}, {0x0a4b, 0x0a4d},
        {0x0a51, 0x0a51}, {0x0a70, 0x0a71}, {0x0a75, 0x0a75},
        {0x200b, 0x200f}, {0x202a, 0x202e}, {0x2060, 0x2064},
        {0xfe00, 0xfe0f}, {0xfe20, 0xfe2f},
    };
    static const uint32_t wide[][2] = {
        {0x1100, 0x115f}, {0x2329, 0x232a}, {0x2e80, 0x303e},
        {0x3041, 0x33ff}, {0x3400, 0x4dbf}, {0x4e00, 0x9fff},
        {0xa000, 0xa4cf}, {0xa960, 0xa97f}, {0xac00, 0xd7a3},
        {0xf900, 0xfaff}, {0xfe10, 0xfe19}, {0xfe30, 0xfe52},
        {0xfe54, 0xfe66}, {0xfe68, 0xfe6b}, {0xff00, 0xff60},
        {0xffe0, 0xffe6}, {0x16fe0, 0x16fe4}, {0x17000, 0x187f7},
        {0x18800, 0x18cd5}, {0x18d00, 0x18d08}, {0x1aff0, 0x1afff},
        {0x1b000, 0x1b152}, {0x1b164, 0x1b167}, {0x1b170, 0x1b2fb},
        {0x1f300, 0x1f64f}, {0x1f900, 0x1f9ff}, {0x20000, 0x2fffd},
        {0x30000, 0x3fffd},
    };

    if (scalar == 0 || scalar < 0x20u || (scalar >= 0x7fu && scalar < 0xa0u)) {
        return 0;
    }
    if (in_ranges(scalar, zero_width, sizeof(zero_width) / sizeof(zero_width[0]))) {
        return 0;
    }
    if (in_ranges(scalar, wide, sizeof(wide) / sizeof(wide[0]))) {
        return 2;
    }
    return 1;
}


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
