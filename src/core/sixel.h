#ifndef NIATEMU_SIXEL_H
#define NIATEMU_SIXEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SIXEL_MAX_WIDTH 1024u
#define SIXEL_MAX_HEIGHT 768u
#define SIXEL_MAX_COLORS 256u

typedef struct SixelDecoder {
    uint16_t *indices;
    uint16_t allocated_rows;
    uint8_t palette[SIXEL_MAX_COLORS][3];
    uint16_t width;
    uint16_t height;
    uint16_t x;
    uint16_t y;
    uint8_t current_color;
    unsigned repeat;
    unsigned params[5];
    uint8_t param_count;
    uint8_t command;
    bool repeat_pending;
    bool overflow;
} SixelDecoder;

void sixel_decoder_init(SixelDecoder *decoder);
void sixel_decoder_byte(SixelDecoder *decoder, uint8_t byte);
/* convert to premultiplied BGRA pixels; caller frees with free(); NULL on overflow/empty */
uint8_t *sixel_decoder_finish(SixelDecoder *decoder, int *width, int *height);

#endif
