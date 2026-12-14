#define _GNU_SOURCE
#include "platform/font_broker.h"
#include "platform/sandbox.h"

#include <fcft/fcft.h>

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>

static bool memory_load(const char *path, const uint8_t **data, size_t *size,
                        void **cookie, void *userdata)
{
    FontBroker *broker = userdata;
    FontBrokerMemory *memory = calloc(1, sizeof(*memory));
    if (memory == NULL) return false;
    if (!font_broker_load(broker, path, memory)) {
        free(memory);
        return false;
    }
    *data = memory->mapping;
    *size = memory->length;
    *cookie = memory;
    return true;
}

static void memory_release(void *cookie, void *userdata)
{
    (void)userdata;
    FontBrokerMemory *memory = cookie;
    if (memory != NULL) {
        font_broker_memory_release(memory);
        free(memory);
    }
}

int main(void)
{
    fcft_init(FCFT_LOG_COLORIZE_NEVER, false, FCFT_LOG_CLASS_ERROR);
    FontBroker broker;
    font_broker_init(&broker);
    if (!font_broker_start(&broker)) {
        fprintf(stderr, "font broker did not start\n");
        return 1;
    }
    fcft_set_memory_face_loader(memory_load, memory_release, &broker);
    const char *before_names[] = {"monospace:size=12"};
    struct fcft_font *before = fcft_from_name(1, before_names, NULL);
    if (before == NULL) {
        fprintf(stderr, "initial font instantiation failed\n");
        return 1;
    }
    if (platform_sandbox_enter() != SANDBOX_ENABLED) {
        fprintf(stderr, "sandbox unavailable in broker test\n");
        return 1;
    }
    const char *after_names[] = {"monospace:size=19"};
    struct fcft_font *after = fcft_from_name(1, after_names, NULL);
    if (after == NULL) {
        fprintf(stderr, "post-sandbox font instantiation failed\n");
        return 1;
    }
    const struct fcft_glyph *glyph = fcft_rasterize_char_utf32(after, 'A', FCFT_SUBPIXEL_NONE);
    if (glyph == NULL || glyph->width == 0 || glyph->height == 0) {
        fprintf(stderr, "post-sandbox glyph rasterization failed\n");
        return 1;
    }
    fcft_destroy(after);
    fcft_destroy(before);
    /* stop must reap the broker child: a zombie still answers
       kill(pid, 0), a reaped pid is gone. this check runs before the
       _exit below that intentionally skips the atexit pipeline */
    pid_t broker_pid = broker.child;
    font_broker_stop(&broker);
    if (broker_pid <= 0 || !(kill(broker_pid, 0) < 0 && errno == ESRCH)) {
        fprintf(stderr, "font broker child %ld not reaped after stop\n", (long)broker_pid);
        return 1;
    }
    fcft_fini();
    /* lsan cannot scan inside the seccomp-confined process it correctly
       confined — leave through _exit, skipping the atexit pipeline */
    fflush(stdout);
    fflush(stderr);
    _exit(0);
}
