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
    /* true only when iso_client_spawn forked the parser in this process.
       broker-spawned and handoff-adopted parsers belong to the broker:
       it reaps them, waitpid here can only fail with ECHILD, and death
       must be probed without waitpid (see iso_client_alive) */
    bool owns_child;
} IsoClient;

/* spawn the parser process for one terminal session. returns false when
   the process or the segment could not be created */
bool iso_client_adopt(IsoClient *client, int control_fd, int shm_fd, pid_t child, uint16_t columns, uint16_t rows);
bool iso_client_spawn(IsoClient *client, const char *parser_path,
                      uint16_t columns, uint16_t rows, const char *shell, const char *cwd);

/* current header — valid whenever the child is alive */
const IsoHeader *iso_client_header(IsoClient *client);

/* copy one consistent frame of visible cells into out (columns*rows
   cells). returns false when a write was in progress throughout the retry
   window — the caller should skip the frame rather than read torn state */
bool iso_client_read_frame(IsoClient *client, IsoCell *out, size_t cell_capacity);

/* resolve a string-region offset within the segment. the pointer is valid
   until the next frame is published — copy out if needed longer */
uint32_t iso_utf8_decode(const char *bytes, size_t length, size_t *consumed);
const char *iso_client_string(IsoClient *client, uint32_t offset);

/* send input bytes toward the shell */
bool iso_client_input(IsoClient *client, const uint8_t *bytes, size_t length);

/* request a resize */
bool iso_client_resize(IsoClient *client, uint16_t columns, uint16_t rows);

/* pollable fd: readable when the parser published a frame or died */
int iso_client_poll_fd(const IsoClient *client);

/* drain wakeup bytes from the control channel. note: this discards any
   parser-to-ui message — once the protocol gains replies (scrollback),
   draining must be replaced by real message demultiplexing */
void iso_client_drain(IsoClient *client);
bool iso_client_alive(IsoClient *client);
void iso_client_destroy(IsoClient *client);

#endif

/* --- renderer-facing view provider -------------------------------------
   converts frames into the TermCellView interface consumed by the drawing
   pipeline. owns a shadow copy of the frame in TermCell form, refreshed
   once per frame by iso_view_refresh; access is pointer-stable until the
   next refresh. lives in the ui process — the shadow is plain data with
   no pointers into the shared segment, so even malicious parser output
   cannot corrupt the ui through this layer beyond wrong pixels. */

#include "core/term.h"
#include "render/render.h"

typedef struct IsoViewState {
    IsoClient *client;
    TermCell *shadow;        /* columns*rows cells in renderer form */
    IsoCell *raw;            /* matching iso cells — grapheme decoding needs offsets */
    IsoCell *scratch;        /* private staging, swapped with raw on full frames */
    size_t capacity;         /* cells per buffer, shared by all three */
    uint16_t columns;
    uint16_t rows;
    uint16_t scroll_offset;
    /* last published frame_counter the shadow was converted from — the
       refresh is a no-op unless the parser actually published again;
       without this gate every single cell access re-copied the entire
       frame (measured: idle ui burned >10% cpu from blink repaints alone) */
    uint32_t refreshed_frame;
    /* a converted frame exists in shadow/raw (first refresh always takes
       the full path, whatever damage range the parser reports) */
    bool has_frame;
    /* next refresh must reconvert everything: geometry changed under a
       failed realloc, or a torn damage-range read may have left the
       shadow/raw pair inconsistent */
    bool force_full;
} IsoViewState;

bool iso_view_init(IsoViewState *state, IsoClient *client, uint16_t columns, uint16_t rows);
/* provider callbacks — also used directly by the link-time shim */
const TermCell *iso_view_cell_at(const void *opaque, uint16_t row, uint16_t column, uint16_t scroll_offset);
size_t iso_view_grapheme(const void *opaque, const TermCell *cell, uint32_t *scalars_out, size_t capacity);
/* copy the newest consistent frame into the shadow. returns false when no
   consistent frame was available — keep showing the previous one */
bool iso_view_refresh(IsoViewState *state);
/* cell-access refresh: converts fresh frames only while the shadow geometry
   is unchanged. a geometry-changing frame requires reallocating the shadow
   family, which would invalidate pointers the renderer is still holding
   (it keeps cell_at results across further cell_at calls) — so the resize
   is deferred to the next full refresh at a safe frame boundary */
bool iso_view_refresh_cell(IsoViewState *state);
TermCellView iso_view_frame(IsoViewState *state);
void iso_view_destroy(IsoViewState *state);
