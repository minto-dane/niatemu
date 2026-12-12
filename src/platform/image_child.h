#ifndef NIATEMU_IMAGE_CHILD_H
#define NIATEMU_IMAGE_CHILD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* image decode happens in a forked helper child: PNG bytes are attacker-
   controlled input (kitty/sixel transfers arrive over ssh), so even a
   decoder vulnerability must not reach the terminal process memory. the
   child installs its own maximally strict syscall filter immediately after
   fork — before parsing anything — and holds no terminal state. if the
   child crashes the feature degrades to no-decode; the terminal is never
   affected. */
typedef struct ImageDecoderChild {
    int to_child[2];
    int from_child[2];
    pid_t pid;
    bool active;
} ImageDecoderChild;

bool image_decoder_start(ImageDecoderChild *child);
void image_decoder_helper_main(int input_fd, int output_fd);
uint8_t *image_decoder_decode(ImageDecoderChild *child, const uint8_t *png, size_t length,
                              int *width, int *height);
void image_decoder_stop(ImageDecoderChild *child);

#endif
