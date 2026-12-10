#ifndef NIATEMU_PTY_STREAM_H
#define NIATEMU_PTY_STREAM_H

#include "platform/pty_posix.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <pthread.h>

#define PTY_STREAM_CAPACITY 262144u

typedef struct PtyStream {
    atomic_size_t head;
    atomic_size_t tail;
    uint8_t bytes[PTY_STREAM_CAPACITY];
} PtyStream;

typedef void (*PtyReaderWake)(void *userdata);

typedef struct PtyReader {
    PosixPty *pty;
    PtyStream *stream;
    PtyReaderWake wake;
    void *wake_userdata;
    pthread_t thread;
    int wake_pipe[2];
    atomic_bool running;
    atomic_bool input_closed;
    atomic_bool input_allowed;
    atomic_bool notification_pending;
} PtyReader;

void pty_stream_init(PtyStream *stream);
size_t pty_stream_read(PtyStream *stream, uint8_t *destination, size_t capacity);
bool pty_reader_start(PtyReader *reader, PosixPty *pty, PtyStream *stream,
                      PtyReaderWake wake, void *wake_userdata);
void pty_reader_stop(PtyReader *reader);
void pty_reader_allow_input(PtyReader *reader);
void pty_reader_clear_notification(PtyReader *reader);
bool pty_reader_input_closed(const PtyReader *reader);

#endif
