#ifndef NIATEMU_IMAGE_DECODE_H
#define NIATEMU_IMAGE_DECODE_H

#include <stddef.h>
#include <stdint.h>

uint8_t *image_decode_rgba(const uint8_t *data, size_t length, int *width, int *height);
void image_decode_free(uint8_t *pixels);
size_t image_base64_decode(const char *text, size_t text_length, uint8_t *output, size_t capacity);

#endif
