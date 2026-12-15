#include "core/sixel.h"

#include <stdlib.h>
#include <string.h>

void sixel_decoder_init(SixelDecoder *decoder)
{
    memset(decoder, 0, sizeof(*decoder));
}

static void sixel_flush_command(SixelDecoder *decoder)
{
    if (decoder->command == '#') {
        if (decoder->param_count >= 5u && decoder->params[1] == 2u) {
            unsigned slot = decoder->params[0] % SIXEL_MAX_COLORS;
            for (unsigned channel = 0; channel < 3u; channel++) {
                unsigned percent = decoder->params[2u + channel] > 100u ? 100u : decoder->params[2u + channel];
                decoder->palette[slot][channel] = (uint8_t)((percent * 255u + 50u) / 100u);
            }
        } else if (decoder->param_count >= 1u) {
            decoder->current_color = (uint8_t)(decoder->params[0] % SIXEL_MAX_COLORS);
        }
    } else if (decoder->command == '!') {
        decoder->repeat = decoder->params[0];
        decoder->repeat_pending = true;
    }
    decoder->command = 0;
    decoder->param_count = 0;
    memset(decoder->params, 0, sizeof(decoder->params));
}

static bool sixel_write_run(SixelDecoder *decoder, uint8_t mask, unsigned count)
{
    /* A sixel covers six rows. Keep fixed stride for overprinting, but
       avoid allocating the full 1.5 MiB canvas for small images. */
    unsigned needed = (unsigned)decoder->y + 6u;
    if (needed > decoder->allocated_rows) {
        unsigned rows = decoder->allocated_rows == 0 ? 6u : decoder->allocated_rows;
        while (rows < needed) rows *= 2u;
        if (rows > SIXEL_MAX_HEIGHT) rows = SIXEL_MAX_HEIGHT;
        size_t stride = SIXEL_MAX_WIDTH * sizeof(*decoder->indices);
        uint16_t *grown = realloc(decoder->indices, rows * stride);
        if (grown == NULL) {
            decoder->overflow = true;
            return false;
        }
        memset(grown + (size_t)decoder->allocated_rows * SIXEL_MAX_WIDTH, 0,
               (rows - decoder->allocated_rows) * stride);
        decoder->indices = grown;
        decoder->allocated_rows = (uint16_t)rows;
    }
    if (count > SIXEL_MAX_WIDTH) count = SIXEL_MAX_WIDTH;
    for (unsigned run = 0; run < count; run++) {
        if (decoder->x >= SIXEL_MAX_WIDTH) {
            decoder->overflow = true;
            return false;
        }
        for (unsigned bit = 0; bit < 6u; bit++) {
            if ((mask & (1u << bit)) == 0) continue;
            unsigned py = (unsigned)decoder->y + bit;
            if (py >= SIXEL_MAX_HEIGHT) {
                decoder->overflow = true;
                return false;
            }
            decoder->indices[(size_t)py * SIXEL_MAX_WIDTH + decoder->x] = (uint16_t)(decoder->current_color + 1u);
            if (py + 1u > decoder->height) decoder->height = (uint16_t)(py + 1u);
        }
        decoder->x++;
        if (decoder->x > decoder->width) decoder->width = decoder->x;
    }
    return true;
}

void sixel_decoder_byte(SixelDecoder *decoder, uint8_t byte)
{
    if (decoder == NULL || decoder->overflow) return;
    if (byte >= (uint8_t)'0' && byte <= (uint8_t)'9') {
        if (decoder->param_count == 0) decoder->param_count = 1;
        unsigned *slot = &decoder->params[decoder->param_count - 1u];
        if (*slot < 100000u) *slot = *slot * 10u + (unsigned)(byte - (uint8_t)'0');
        return;
    }
    if (byte == (uint8_t)';') {
        if (decoder->param_count < 5u) decoder->param_count++;
        return;
    }
    if (byte == (uint8_t)'#' || byte == (uint8_t)'!' || byte == (uint8_t)'"') {
        sixel_flush_command(decoder);
        decoder->command = byte;
        decoder->param_count = 0;
        memset(decoder->params, 0, sizeof(decoder->params));
        return;
    }
    sixel_flush_command(decoder);
    if (byte >= 0x3f && byte <= 0x7e) {
        unsigned count = decoder->repeat_pending ? decoder->repeat : 1u;
        decoder->repeat = 0;
        decoder->repeat_pending = false;
        (void)sixel_write_run(decoder, (uint8_t)(byte - 0x3f), count);
    } else if (byte == (uint8_t)'$') {
        decoder->x = 0;
    } else if (byte == (uint8_t)'-') {
        decoder->x = 0;
        if ((unsigned)decoder->y + 6u < SIXEL_MAX_HEIGHT) decoder->y = (uint16_t)(decoder->y + 6u);
        else decoder->overflow = true;
    }
}

uint8_t *sixel_decoder_finish(SixelDecoder *decoder, int *width, int *height)
{
    if (decoder == NULL) return NULL;
    decoder->allocated_rows = 0;
    if (width == NULL || height == NULL || decoder->overflow || decoder->indices == NULL ||
        decoder->width == 0 || decoder->height == 0) {
        free(decoder->indices);
        decoder->indices = NULL;
        return NULL;
    }
    size_t count = (size_t)decoder->width * decoder->height;
    uint8_t *rgba = malloc(count * 4u);
    if (rgba == NULL) {
        free(decoder->indices);
        decoder->indices = NULL;
        return NULL;
    }
    for (size_t index = 0; index < count; index++) {
        unsigned px = (unsigned)(index % decoder->width);
        unsigned py = (unsigned)(index / decoder->width);
        uint16_t stored = decoder->indices[(size_t)py * SIXEL_MAX_WIDTH + px];
        uint8_t *out = rgba + index * 4u;
        if (stored == 0) {
            out[0] = 0;
            out[1] = 0;
            out[2] = 0;
            out[3] = 0;
        } else {
            uint8_t color = (uint8_t)(stored - 1u);
            out[0] = decoder->palette[color][2];
            out[1] = decoder->palette[color][1];
            out[2] = decoder->palette[color][0];
            out[3] = 255u;
        }
    }
    *width = decoder->width;
    *height = decoder->height;
    free(decoder->indices);
    decoder->indices = NULL;
    return rgba;
}
