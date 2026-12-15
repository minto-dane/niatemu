#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "platform/pty_hub.h"

#include <errno.h>
#include <poll.h>
#include <string.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>

static void hub_notify_slot(PtyHub *hub, PtyHubSlot *slot)
{
    if (!atomic_exchange_explicit(&slot->notification_pending, true, memory_order_acq_rel)) {
        hub->wake(hub->wake_userdata);
    }
}

static void wake_hub_thread(PtyHub *hub)
{
    if (hub->wake_pipe[1] >= 0) {
        ssize_t result = write(hub->wake_pipe[1], "x", 1);
        (void)result;
    }
}

static void drain_pipe(int fd)
{
    uint8_t bytes[64];
    ssize_t result = read(fd, bytes, sizeof(bytes));
    (void)result;
}

static void *pty_hub_main(void *argument)
{
    PtyHub *hub = argument;
    uint32_t acknowledged = 0;
    while (atomic_load_explicit(&hub->running, memory_order_acquire)) {
        struct pollfd descriptors[PTY_HUB_MAX_SESSIONS + 1u];
        unsigned slots[PTY_HUB_MAX_SESSIONS + 1u];
        size_t count = 0;
        for (unsigned index = 0; index < PTY_HUB_MAX_SESSIONS; index++) {
            PtyHubSlot *slot = &hub->slots[index];
            if (!atomic_load_explicit(&slot->active, memory_order_acquire) ||
                atomic_load_explicit(&slot->input_closed, memory_order_acquire)) continue;
            int fd = atomic_load_explicit(&slot->fd, memory_order_acquire);
            if (fd < 0) continue;
            size_t out_head = atomic_load_explicit(&slot->output.head, memory_order_acquire);
            size_t out_tail = atomic_load_explicit(&slot->output.tail, memory_order_acquire);
            short events = POLLIN;
            if (out_tail != out_head) events = (short)(events | POLLOUT);
            descriptors[count] = (struct pollfd){.fd = fd, .events = events, .revents = 0};
            slots[count] = index;
            count++;
        }
        descriptors[count] = (struct pollfd){.fd = hub->wake_pipe[0], .events = POLLIN, .revents = 0};
        slots[count] = UINT32_MAX;
        count++;

        int result = poll(descriptors, (nfds_t)count, -1);
        if (result < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if ((descriptors[count - 1u].revents & POLLIN) != 0) {
            drain_pipe(hub->wake_pipe[0]);
            uint32_t epoch = atomic_load_explicit(&hub->deactivate_epoch, memory_order_acquire);
            /* Only deactivation has a reader on the ack pipe. Sending a
               word per key eventually fills it and blocks the hub. */
            if (epoch != acknowledged) {
                ssize_t ack;
                do {
                    ack = write(hub->ack_pipe[1], &epoch, sizeof(epoch));
                } while (ack < 0 && errno == EINTR);
                if (ack == (ssize_t)sizeof(epoch)) acknowledged = epoch;
            }
            continue;
        }
        for (size_t descriptor_index = 0; descriptor_index + 1u < count; descriptor_index++) {
            unsigned slot_index = slots[descriptor_index];
            PtyHubSlot *slot = &hub->slots[slot_index];
            if ((descriptors[descriptor_index].revents & POLLOUT) != 0) {
                /* flush queued output: the master fd is non-blocking, so a
                   partial write is committed by its actual byte count and the
                   rest stays queued for the next POLLOUT round */
                size_t out_head = atomic_load_explicit(&slot->output.head, memory_order_relaxed);
                size_t out_tail = atomic_load_explicit(&slot->output.tail, memory_order_acquire);
                size_t pending = out_tail - out_head;
                if (pending != 0) {
                    size_t position = out_head % PTY_STREAM_CAPACITY;
                    size_t first = PTY_STREAM_CAPACITY - position;
                    if (first > pending) first = pending;
                    if (first > 8192u) first = 8192u;
                    ssize_t written = write(descriptors[descriptor_index].fd, slot->output.bytes + position, first);
                    if (written > 0) {
                        atomic_store_explicit(&slot->output.head, out_head + (size_t)written, memory_order_release);
                    }
                }
            }
            if ((descriptors[descriptor_index].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) == 0) continue;
            size_t head = atomic_load_explicit(&slot->stream.head, memory_order_acquire);
            size_t tail = atomic_load_explicit(&slot->stream.tail, memory_order_acquire);
            size_t free_space = PTY_STREAM_CAPACITY - (tail - head);
            if (free_space == 0) {
                struct timespec pause_time = {.tv_sec = 0, .tv_nsec = 1000000};
                (void)nanosleep(&pause_time, NULL);
                continue;
            }
            /* Read into the producer-owned contiguous slice. Publish only
               after the syscall; the consumer cannot see partial data. */
            size_t position = tail % PTY_STREAM_CAPACITY;
            size_t capacity = PTY_STREAM_CAPACITY - position;
            if (capacity > free_space) capacity = free_space;
            if (capacity > 8192u) capacity = 8192u;
            ssize_t length = read(descriptors[descriptor_index].fd, slot->stream.bytes + position, capacity);
            if (length > 0) {
                size_t write_length = (size_t)length;
                atomic_store_explicit(&slot->stream.tail, tail + write_length, memory_order_release);
                hub_notify_slot(hub, slot);
                continue;
            }
            if (length == 0 ||
                (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) ||
                (descriptors[descriptor_index].revents & (POLLHUP | POLLERR | POLLNVAL)) != 0) {
                atomic_store_explicit(&slot->input_closed, true, memory_order_release);
                hub_notify_slot(hub, slot);
            }
        }
    }
    return NULL;
}

bool pty_hub_start(PtyHub *hub, PtyHubWake wake, void *wake_userdata)
{
    for (unsigned index = 0; index < PTY_HUB_MAX_SESSIONS; index++) {
        PtyHubSlot *slot = &hub->slots[index];
        atomic_init(&slot->active, false);
        atomic_init(&slot->input_closed, false);
        atomic_init(&slot->notification_pending, false);
        atomic_init(&slot->fd, -1);
        pty_stream_init(&slot->stream);
    }
    hub->wake_pipe[0] = -1;
    hub->wake_pipe[1] = -1;
    hub->ack_pipe[0] = -1;
    hub->ack_pipe[1] = -1;
    hub->wake = wake;
    hub->wake_userdata = wake_userdata;
    atomic_init(&hub->running, true);
    atomic_init(&hub->deactivate_epoch, 0);
    #ifdef __linux__
    if (pipe2(hub->wake_pipe, O_CLOEXEC) != 0 || pipe2(hub->ack_pipe, O_CLOEXEC) != 0) {
#else
    if (pipe(hub->wake_pipe) != 0 || pipe(hub->ack_pipe) != 0) {
#endif
    (void)fcntl(hub->wake_pipe[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(hub->wake_pipe[1], F_SETFD, FD_CLOEXEC);
    (void)fcntl(hub->ack_pipe[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(hub->ack_pipe[1], F_SETFD, FD_CLOEXEC);
        atomic_store(&hub->running, false);
        if (hub->wake_pipe[0] >= 0) close(hub->wake_pipe[0]);
        if (hub->wake_pipe[1] >= 0) close(hub->wake_pipe[1]);
        return false;
    }
    if (pthread_create(&hub->thread, NULL, pty_hub_main, hub) != 0) {
        atomic_store(&hub->running, false);
        close(hub->wake_pipe[0]);
        close(hub->wake_pipe[1]);
        hub->wake_pipe[0] = -1;
        hub->wake_pipe[1] = -1;
        return false;
    }
    return true;
}

int pty_hub_attach(PtyHub *hub, int fd)
{
    for (unsigned index = 0; index < PTY_HUB_MAX_SESSIONS; index++) {
        PtyHubSlot *slot = &hub->slots[index];
        bool expected = false;
        if (atomic_compare_exchange_strong_explicit(&slot->active, &expected, true,
                                                  memory_order_acq_rel, memory_order_acquire)) {
            pty_stream_init(&slot->stream);
            pty_stream_init(&slot->output);
            atomic_store_explicit(&slot->input_closed, false, memory_order_release);
            atomic_store_explicit(&slot->notification_pending, false, memory_order_release);
            atomic_store_explicit(&slot->fd, fd, memory_order_release);
            wake_hub_thread(hub);
            return (int)index;
        }
    }
    return -1;
}

size_t pty_hub_read(PtyHub *hub, unsigned slot_index, uint8_t *destination, size_t capacity)
{
    if (slot_index >= PTY_HUB_MAX_SESSIONS) return 0;
    return pty_stream_read(&hub->slots[slot_index].stream, destination, capacity);
}

void pty_hub_clear_notification(PtyHub *hub, unsigned slot_index)
{
    if (slot_index < PTY_HUB_MAX_SESSIONS) {
        atomic_store_explicit(&hub->slots[slot_index].notification_pending, false, memory_order_release);
    }
}

bool pty_hub_input_closed(PtyHub *hub, unsigned slot_index)
{
    return slot_index < PTY_HUB_MAX_SESSIONS &&
           atomic_load_explicit(&hub->slots[slot_index].input_closed, memory_order_acquire);
}

void pty_hub_deactivate(PtyHub *hub, unsigned slot_index)
{
    if (slot_index >= PTY_HUB_MAX_SESSIONS) return;
    PtyHubSlot *slot = &hub->slots[slot_index];
    atomic_store_explicit(&slot->fd, -1, memory_order_release);
    atomic_store_explicit(&slot->active, false, memory_order_release);
    uint32_t epoch = atomic_fetch_add_explicit(&hub->deactivate_epoch, 1, memory_order_acq_rel) + 1u;
    wake_hub_thread(hub);
    if (hub->ack_pipe[0] >= 0) {
        /* bounded wait: if the hub thread is dead or stuck, a missing ack
           must never freeze the UI thread — the deactivate itself is
           already visible to the hub through the atomic slot stores, the
           ack only orders the fd-close that follows */
        unsigned long waited_ms = 0;
        bool matched = false;
        while (!matched && waited_ms < 2000ul) {
            struct pollfd readiness = {.fd = hub->ack_pipe[0], .events = POLLIN, .revents = 0};
            int ready = poll(&readiness, 1, 100);
            if (ready < 0 && errno == EINTR) continue;
            if (ready <= 0) {
                waited_ms += 100;
                continue;
            }
            uint32_t acknowledged = 0;
            uint8_t *position = (uint8_t *)&acknowledged;
            size_t remaining = sizeof(acknowledged);
            bool complete = true;
            while (remaining != 0) {
                ssize_t result = read(hub->ack_pipe[0], position, remaining);
                if (result < 0 && errno == EINTR) continue;
                if (result <= 0) {
                    complete = false;
                    break;
                }
                position += (size_t)result;
                remaining -= (size_t)result;
            }
            if (!complete) break;
            matched = acknowledged == epoch;
        }
    }
}

void pty_hub_stop(PtyHub *hub)
{
    atomic_store_explicit(&hub->running, false, memory_order_release);
    wake_hub_thread(hub);
    (void)pthread_join(hub->thread, NULL);
    if (hub->wake_pipe[0] >= 0) close(hub->wake_pipe[0]);
    if (hub->wake_pipe[1] >= 0) close(hub->wake_pipe[1]);
    if (hub->ack_pipe[0] >= 0) close(hub->ack_pipe[0]);
    if (hub->ack_pipe[1] >= 0) close(hub->ack_pipe[1]);
    hub->wake_pipe[0] = -1;
    hub->wake_pipe[1] = -1;
    hub->ack_pipe[0] = -1;
    hub->ack_pipe[1] = -1;
}

size_t pty_hub_write_fd(PtyHub *hub, int fd, const uint8_t *bytes, size_t length)
{
    if (hub == NULL || bytes == NULL) return 0;
    PtyHubSlot *slot = NULL;
    for (unsigned index = 0; index < PTY_HUB_MAX_SESSIONS; index++) {
        PtyHubSlot *candidate = &hub->slots[index];
        if (atomic_load_explicit(&candidate->active, memory_order_acquire) &&
            atomic_load_explicit(&candidate->fd, memory_order_acquire) == fd) {
            slot = candidate;
            break;
        }
    }
    if (slot == NULL) return 0;
    size_t written = 0;
    while (written < length) {
        size_t head = atomic_load_explicit(&slot->output.head, memory_order_acquire);
        size_t tail = atomic_load_explicit(&slot->output.tail, memory_order_relaxed);
        size_t free_space = PTY_STREAM_CAPACITY - (tail - head);
        if (free_space == 0) {
            /* flow control: a child that never reads cannot be written to
               faster than it drains — but only the writer of more than the
               queue capacity ever waits, and 1ms slices keep the wait
               interruptible by session teardown */
            if (!atomic_load_explicit(&slot->active, memory_order_acquire)) break;
            wake_hub_thread(hub);
            struct timespec pause_time = {.tv_sec = 0, .tv_nsec = 1000000};
            (void)nanosleep(&pause_time, NULL);
            continue;
        }
        size_t chunk = free_space < length - written ? free_space : length - written;
        size_t position = tail % PTY_STREAM_CAPACITY;
        size_t first = PTY_STREAM_CAPACITY - position;
        if (first > chunk) first = chunk;
        memcpy(slot->output.bytes + position, bytes + written, first);
        if (first < chunk) memcpy(slot->output.bytes, bytes + written + first, chunk - first);
        atomic_store_explicit(&slot->output.tail, tail + chunk, memory_order_release);
        written += chunk;
        wake_hub_thread(hub);
    }
    return written;
}
