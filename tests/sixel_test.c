#include "core/sixel.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "CHECK failed at line %d: %s\n", __LINE__, #condition); \
        return 1; \
    } \
} while (0)

static void feed(SixelDecoder *decoder, const char *data)
{
    for (const char *byte = data; *byte != '\0'; byte++) {
        sixel_decoder_byte(decoder, (uint8_t)*byte);
    }
}

int main(void)
{
    /* solid 4x6 block of color 1 red */
    SixelDecoder decoder;
    sixel_decoder_init(&decoder);
    feed(&decoder, "#1;2;100;0;0#1!4~");
    int width = 0;
    int height = 0;
    uint8_t *rgba = sixel_decoder_finish(&decoder, &width, &height);
    CHECK(rgba != NULL);
    CHECK(width == 4);
    CHECK(height == 6);
    CHECK(rgba[0] == 0 && rgba[1] == 0 && rgba[2] == 255 && rgba[3] == 255);
    free(rgba);

    /* newline advances six rows; unset pixels stay transparent */
    sixel_decoder_init(&decoder);
    feed(&decoder, "#1;2;0;100;0#1~~-~");
    rgba = sixel_decoder_finish(&decoder, &width, &height);
    CHECK(rgba != NULL);
    CHECK(width == 2);
    CHECK(height == 12);
    /* second pixel of first row is green opaque */
    size_t first_row_second = 1u;
    CHECK(rgba[first_row_second * 4u + 3u] == 255u);
    /* row 7 (index 6) first pixel written after newline */
    size_t last = (size_t)6u * (size_t)width;
    CHECK(rgba[last * 4u + 3u] == 255u);
    CHECK(rgba[(last + 1u) * 4u + 3u] == 0);
    free(rgba);

    /* Jump to the last band without touching any intervening rows. */
    sixel_decoder_init(&decoder);
    feed(&decoder, "~");
    for (unsigned band = 1; band < SIXEL_MAX_HEIGHT / 6u; band++) feed(&decoder, "-");
    feed(&decoder, "!2~");
    rgba = sixel_decoder_finish(&decoder, &width, &height);
    CHECK(rgba != NULL && width == 2 && height == SIXEL_MAX_HEIGHT);
    CHECK(rgba[3] == 255u && rgba[4 * 20 + 3] == 0);
    CHECK(rgba[SIXEL_MAX_HEIGHT * 8u - 1u] == 255u);
    free(rgba);

    /* repeat counts and carriage return */
    sixel_decoder_init(&decoder);
    feed(&decoder, "#1;2;0;0;100#1!10~$!5~");
    rgba = sixel_decoder_finish(&decoder, &width, &height);
    CHECK(rgba != NULL);
    CHECK(width == 10);
    free(rgba);

    /* overflow produces no image */
    sixel_decoder_init(&decoder);
    for (int index = 0; index < 200; index++) feed(&decoder, "-");
    feed(&decoder, "~");
    rgba = sixel_decoder_finish(&decoder, &width, &height);
    CHECK(rgba == NULL);

    /* empty input produces no image */
    sixel_decoder_init(&decoder);
    rgba = sixel_decoder_finish(&decoder, &width, &height);
    CHECK(rgba == NULL);

    printf("sixel decoder tests passed\n");
    return 0;
}
