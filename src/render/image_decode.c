#include "image_decode.h"

#include <stdlib.h>
#include <string.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_NO_GIF
#define STBI_NO_BMP
#define STBI_NO_PSD
#define STBI_NO_TGA
#define STBI_NO_HDR
#define STBI_NO_PIC
#define STBI_NO_PNM
#define STBI_ONLY_PNG
#define STBI_NO_FAILURE_STRINGS
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-qual"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wdouble-promotion"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wmissing-prototypes"
#pragma GCC diagnostic ignored "-Wstrict-prototypes"
#pragma GCC diagnostic ignored "-Wunused-value"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#if !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
#pragma GCC diagnostic ignored "-Wtype-limits"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#define STBI_MAX_DIMENSIONS IMAGE_DECODE_MAX_DIMENSION
/* third-party decoder header — its internal type-punning is upstream's
   design, not ours to fix; suppress project-level alignment pedantry for
   the inclusion only */
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wcast-align"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-align"
#endif
#include "stb_image.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
#pragma GCC diagnostic pop

uint8_t *image_decode_rgba(const uint8_t *data, size_t length, int *width, int *height)
{
    if (data == NULL || length == 0 || length > IMAGE_DECODE_MAX_INPUT || width == NULL || height == NULL) {
        return NULL;
    }
    int w = 0;
    int h = 0;
    int channels = 0;
    /* validate dimensions from the header before decoding: stb_image
       allocates w*h*4 up front, so a hostile header reaching the decoder
       first is a memory-exhaustion vector (the input cap does not bound the
       decoded size — a small PNG can claim enormous dimensions) */
    if (!stbi_info_from_memory(data, (int)length, &w, &h, &channels) ||
        w <= 0 || h <= 0 || w > IMAGE_DECODE_MAX_DIMENSION || h > IMAGE_DECODE_MAX_DIMENSION ||
        (size_t)w * (size_t)h > IMAGE_DECODE_MAX_PIXELS) {
        return NULL;
    }
    unsigned char *decoded = stbi_load_from_memory(data, (int)length, &w, &h, &channels, 4);
    if (decoded == NULL || w <= 0 || h <= 0 || w > IMAGE_DECODE_MAX_DIMENSION ||
        h > IMAGE_DECODE_MAX_DIMENSION || (size_t)w * (size_t)h > IMAGE_DECODE_MAX_PIXELS) {
        if (decoded != NULL) stbi_image_free(decoded);
        return NULL;
    }
    *width = w;
    *height = h;
    size_t count = (size_t)w * (size_t)h;
    for (size_t index = 0; index < count; index++) {
        unsigned char *pixel = decoded + index * 4u;
        unsigned alpha = pixel[3];
        unsigned char red = (unsigned char)((pixel[0] * alpha + 127u) / 255u);
        unsigned char green = (unsigned char)((pixel[1] * alpha + 127u) / 255u);
        unsigned char blue = (unsigned char)((pixel[2] * alpha + 127u) / 255u);
        pixel[0] = blue;
        pixel[1] = green;
        pixel[2] = red;
    }
    return decoded;
}

void image_decode_free(uint8_t *pixels)
{
    if (pixels != NULL) stbi_image_free(pixels);
}

static int base64_value(char byte)
{
    if (byte >= 'A' && byte <= 'Z') return byte - 'A';
    if (byte >= 'a' && byte <= 'z') return byte - 'a' + 26;
    if (byte >= '0' && byte <= '9') return byte - '0' + 52;
    if (byte == '+') return 62;
    if (byte == '/') return 63;
    return -1;
}

size_t image_base64_decode(const char *text, size_t text_length, uint8_t *output, size_t capacity)
{
    if (text == NULL || output == NULL) return 0;
    size_t written = 0;
    unsigned accumulator = 0;
    unsigned bits = 0;
    for (size_t index = 0; index < text_length; index++) {
        char byte = text[index];
        if (byte == '=' || byte == '\0') break;
        int value = base64_value(byte);
        if (value < 0) continue;
        accumulator = (accumulator << 6u) | (unsigned)value;
        bits += 6u;
        if (bits >= 8u) {
            bits -= 8u;
            if (written >= capacity) return written;
            output[written++] = (uint8_t)((accumulator >> bits) & 0xffu);
        }
    }
    return written;
}
