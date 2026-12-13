#ifndef ISO_CLIENT_H
#define ISO_CLIENT_H

/* ui-side client for the parser isolation protocol: spawns and supervises
   the memory-safe parser process, maps its shared memory segment, and
   provides frame-accurate read access. reads are seqlock-guarded — callers
   either get a consistent frame or nothing. */

#include "isolation/iso_protocol.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

typedef struct IsoClient {
    int control_fd;
    int shm_fd;
    pid_t child;
    uint8_t *base;
    size_t segment_size;
    uint32_t last_frame;
} IsoClient;

/* spawn the parser process for one terminal session. returns false when
   the process or the segment could not be created */
bool iso_client_spawn(IsoClient *client, const char *parser_path,
                      uint16_t columns, uint16_t rows, const char *shell);

/* current header — valid whenever the child is alive */
const IsoHeader *iso_client_header(IsoClient *client);

/* copy one consistent frame of visible cells into out (columns*rows
   cells). returns false when a write was in progress throughout the retry
   window — the caller should skip the frame rather than read torn state */
bool iso_client_read_frame(IsoClient *client, IsoCell *out, size_t cell_capacity);

/* resolve a string-region offset within the segment. the pointer is valid
   until the next frame is published — copy out if needed longer */
const char *iso_client_string(IsoClient *client, uint32_t offset);

/* send input bytes toward the shell */
bool iso_client_input(IsoClient *client, const uint8_t *bytes, size_t length);

/* request a resize */
bool iso_client_resize(IsoClient *client, uint16_t columns, uint16_t rows);

/* pollable fd: readable when the parser published a frame or died */
int iso_client_poll_fd(const IsoClient *client);

bool iso_client_alive(IsoClient *client);
void iso_client_destroy(IsoClient *client);

#endif
