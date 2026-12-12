#ifndef NIATEMU_PLATFORM_PTY_HUB_H
#define NIATEMU_PLATFORM_PTY_HUB_H

#include "platform/pty_stream.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <pthread.h>

#define PTY_HUB_MAX_SESSIONS 8u

typedef struct PtyHubSlot {
    atomic_bool active;
    atomic_bool input_closed;
    atomic_bool notification_pending;
    atomic_int fd;
    PtyStream stream;
    PtyStream output;
} PtyHubSlot;

typedef void (*PtyHubWake)(void *userdata);

typedef struct PtyHub {
    pthread_t thread;
    int wake_pipe[2];
    int ack_pipe[2];
    atomic_bool running;
    atomic_uint deactivate_epoch;
    PtyHubWake wake;
    void *wake_userdata;
    PtyHubSlot slots[PTY_HUB_MAX_SESSIONS];
} PtyHub;

bool pty_hub_start(PtyHub *hub, PtyHubWake wake, void *wake_userdata);
int pty_hub_attach(PtyHub *hub, int fd);
size_t pty_hub_read(PtyHub *hub, unsigned slot, uint8_t *destination, size_t capacity);
size_t pty_hub_write_fd(PtyHub *hub, int fd, const uint8_t *bytes, size_t length);
void pty_hub_clear_notification(PtyHub *hub, unsigned slot);
bool pty_hub_input_closed(PtyHub *hub, unsigned slot);
void pty_hub_deactivate(PtyHub *hub, unsigned slot);
void pty_hub_stop(PtyHub *hub);

#endif
