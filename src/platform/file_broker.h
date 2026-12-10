#ifndef NIATEMU_PLATFORM_FILE_BROKER_H
#define NIATEMU_PLATFORM_FILE_BROKER_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#define FILE_BROKER_MAX_PATH 1024u
#define FILE_BROKER_MAX_BYTES (16u * 1024u * 1024u)

/* Privilege-separated read-only file access broker. Started before the
 * sandbox is entered; the unsandboxed child process serves file contents
 * over a pipe so the sandboxed terminal never needs openat. Requests are
 * only ever triggered by explicit user gestures (drag-and-drop), and the
 * broker is strictly read-only: no writes, no truncation, O_NOFOLLOW. */
typedef struct FileBroker {
    int request_fd;
    int response_fd;
    pid_t child;
} FileBroker;

void file_broker_init(FileBroker *broker);
bool file_broker_start(FileBroker *broker);
/* reads up to capacity bytes of path into buffer; returns byte count, 0 on failure */
size_t file_broker_read(FileBroker *broker, const char *path, void *buffer, size_t capacity);
void file_broker_stop(FileBroker *broker);

#endif
