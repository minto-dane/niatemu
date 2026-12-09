#define _POSIX_C_SOURCE 200809L

#include "platform/pty_stream.h"

#include <errno.h>
#include <poll.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static size_t stream_used(const PtyStream *stream)
{
    size_t head = atomic_load_explicit(&stream->head, memory_order_acquire);
    size_t tail = atomic_load_explicit(&stream->tail, memory_order_acquire);
    return tail - head;
}

static void stream_write(PtyStream *stream, const uint8_t *bytes, size_t length)
{
    size_t tail = atomic_load_explicit(&stream->tail, memory_order_relaxed);
    size_t position = tail % PTY_STREAM_CAPACITY;
    size_t first = PTY_STREAM_CAPACITY - position;
    if (first > length) first = length;
    memcpy(stream->bytes + position, bytes, first);
    if (first < length) {
        memcpy(stream->bytes, bytes + first, length - first);
    }
    atomic_store_explicit(&stream->tail, tail + length, memory_order_release);
}

void pty_stream_init(PtyStream *stream)
{
    atomic_init(&stream->head, 0);
    atomic_init(&stream->tail, 0);
}

size_t pty_stream_read(PtyStream *stream, uint8_t *destination, size_t capacity)
{
    size_t head = atomic_load_explicit(&stream->head, memory_order_relaxed);
    size_t tail = atomic_load_explicit(&stream->tail, memory_order_acquire);
    size_t available = tail - head;
    if (available > capacity) available = capacity;
    if (available == 0) {
        return 0;
    }
    size_t position = head % PTY_STREAM_CAPACITY;
    size_t first = PTY_STREAM_CAPACITY - position;
    if (first > available) first = available;
    memcpy(destination, stream->bytes + position, first);
    if (first < available) {
        memcpy(destination + first, stream->bytes, available - first);
    }
    atomic_store_explicit(&stream->head, head + available, memory_order_release);
    return available;
}

static void notify_ui(PtyReader *reader)
{
    if (!atomic_exchange_explicit(&reader->notification_pending, true, memory_order_acq_rel)) {
        reader->wake(reader->wake_userdata);
    }
}

static void *pty_reader_main(void *argument)
{
    PtyReader *reader = argument;
    uint8_t input[8192];
    while (atomic_load_explicit(&reader->running, memory_order_acquire) &&
           !atomic_load_explicit(&reader->input_allowed, memory_order_acquire)) {
        struct timespec pause_time = {.tv_sec = 0, .tv_nsec = 1000000};
        nanosleep(&pause_time, NULL);
    }
    while (atomic_load_explicit(&reader->running, memory_order_acquire)) {
        size_t used = stream_used(reader->stream);
        size_t free_space = PTY_STREAM_CAPACITY - used;
        if (free_space == 0) {
            struct timespec pause_time = {.tv_sec = 0, .tv_nsec = 1000000};
            nanosleep(&pause_time, NULL);
            continue;
        }

        struct pollfd descriptors[2] = {
            {.fd = reader->pty->master, .events = POLLIN, .revents = 0},
            {.fd = reader->wake_pipe[0], .events = POLLIN, .revents = 0},
        };
        int poll_result = poll(descriptors, 2, -1);
        if (poll_result < 0) {
            if (errno == EINTR) continue;
            atomic_store_explicit(&reader->input_closed, true, memory_order_release);
            notify_ui(reader);
            break;
        }
        if (poll_result == 0) {
            continue;
        }
        if ((descriptors[1].revents & POLLIN) != 0 &&
            !atomic_load_explicit(&reader->running, memory_order_acquire)) {
            break;
        }
        if ((descriptors[0].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) == 0) {
            continue;
        }

        size_t capacity = free_space < sizeof(input) ? free_space : sizeof(input);
        ssize_t length = posix_pty_read(reader->pty, input, capacity);
        if (length > 0) {
            stream_write(reader->stream, input, (size_t)length);
            notify_ui(reader);
            continue;
        }
        if (length == 0 ||
            (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) ||
            (descriptors[0].revents & (POLLHUP | POLLERR | POLLNVAL)) != 0) {
            atomic_store_explicit(&reader->input_closed, true, memory_order_release);
            notify_ui(reader);
            break;
        }
    }
    return NULL;
}

bool pty_reader_start(PtyReader *reader, PosixPty *pty, PtyStream *stream,
                      PtyReaderWake wake, void *wake_userdata)
{
    reader->pty = pty;
    reader->stream = stream;
    reader->wake = wake;
    reader->wake_userdata = wake_userdata;
    atomic_init(&reader->running, true);
    atomic_init(&reader->input_closed, false);
    atomic_init(&reader->input_allowed, false);
    atomic_init(&reader->notification_pending, false);
    reader->wake_pipe[0] = -1;
    reader->wake_pipe[1] = -1;
    if (pipe(reader->wake_pipe) != 0) {
        atomic_store(&reader->running, false);
        return false;
    }
    if (pthread_create(&reader->thread, NULL, pty_reader_main, reader) != 0) {
        atomic_store(&reader->running, false);
        close(reader->wake_pipe[0]);
        close(reader->wake_pipe[1]);
        reader->wake_pipe[0] = -1;
        reader->wake_pipe[1] = -1;
        return false;
    }
    return true;
}

void pty_reader_stop(PtyReader *reader)
{
    atomic_store_explicit(&reader->running, false, memory_order_release);
    if (reader->wake_pipe[1] >= 0) {
        ssize_t wake_result = write(reader->wake_pipe[1], "x", 1);
        (void)wake_result;
    }
    (void)pthread_join(reader->thread, NULL);
    if (reader->wake_pipe[0] >= 0) close(reader->wake_pipe[0]);
    if (reader->wake_pipe[1] >= 0) close(reader->wake_pipe[1]);
    reader->wake_pipe[0] = -1;
    reader->wake_pipe[1] = -1;
}

void pty_reader_allow_input(PtyReader *reader)
{
    atomic_store_explicit(&reader->input_allowed, true, memory_order_release);
}

void pty_reader_clear_notification(PtyReader *reader)
{
    atomic_store_explicit(&reader->notification_pending, false, memory_order_release);
}

bool pty_reader_input_closed(const PtyReader *reader)
{
    return atomic_load_explicit(&reader->input_closed, memory_order_acquire);
}
