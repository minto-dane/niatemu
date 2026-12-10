#ifndef NIATEMU_CORE_UNICODE_H
#define NIATEMU_CORE_UNICODE_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

typedef struct TermUtf8Decoder {
    uint32_t scalar;
    uint32_t minimum;
    uint8_t needed;
} TermUtf8Decoder;

typedef enum TermUtf8Result {
    TERM_UTF8_INCOMPLETE = 0,
    TERM_UTF8_SCALAR = 1,
    TERM_UTF8_INVALID = 2,
} TermUtf8Result;

void term_utf8_reset(TermUtf8Decoder *decoder);
TermUtf8Result term_utf8_feed(TermUtf8Decoder *decoder, uint8_t byte, uint32_t *scalar_out);
int term_unicode_width(uint32_t scalar);
bool term_unicode_ambiguous_width(uint32_t scalar);
size_t term_utf8_encode(uint32_t scalar, uint8_t destination[4]);


#endif
