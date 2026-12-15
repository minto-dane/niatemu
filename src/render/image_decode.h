#ifndef NIATEMU_IMAGE_DECODE_H
#define NIATEMU_IMAGE_DECODE_H

#include <stddef.h>
#include <stdint.h>

/* Keep the compressed input, side, pixel count and decoded RGBA budgets
   consistent across the decoder helper, fallback decoder and UI cache. */
#define IMAGE_DECODE_MAX_INPUT (32u * 1024u * 1024u)
#define IMAGE_DECODE_MAX_DIMENSION 8192
#define IMAGE_DECODE_MAX_PIXELS (32u * 1024u * 1024u) /* 32 Mi pixels = 128 MiB RGBA */

uint8_t *image_decode_rgba(const uint8_t *data, size_t length, int *width, int *height);
void image_decode_free(uint8_t *pixels);
size_t image_base64_decode(const char *text, size_t text_length, uint8_t *output, size_t capacity);

#endif
