/* iso_term_shim.c — drop-in implementation of the public termcore API on
   top of the memory-safe parser process. linked into the niatemu-iso
   binary INSTEAD of the in-process termcore objects, so the entire ui
   (sdl_platform, workspace, renderer) runs unchanged while every byte of
   untrusted terminal input is parsed inside the fil-c process.
   see docs/parser-isolation-threat-model.md and
   docs/isolation-integration-status.md for the architecture. */

#define _GNU_SOURCE
#include "isolation/iso_client.h"
#include "isolation/iso_term_shim.h"
#include "platform/session_broker.h"
#include "core/term.h"
#include "core/unicode.h"
#include <stdlib.h>
#include <stdint.h>
#include <pthread.h>
#include <sys/stat.h>
#include <alloca.h>
#include <sys/socket.h>
#include <sys/mman.h>
#include <errno.h>
#include <poll.h>
#include <unistd.h>
#include <sys/types.h>
#include <string.h>
#include <stdio.h>

/* every IsoCell/IsoHeader view in this file is a cast onto the shared
   memory region, whose base is an mmap() result — page-aligned by the
   posix contract, so the alignment increase cannot actually occur.
   -Wcast-align cannot see through the uint8_t* storage type */
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wcast-align"
#elif defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wcast-align"
#endif

/* the shim object masquerades as an opaque TermTerminal. ownership: one
   parser process + one shadow view per shim instance */
typedef struct IsoInputBridge {
    int ui_fd;        /* handed to the ui as PosixPty.master */
    int pair_fd;      /* multiplexer side */
    IsoClient *client;
    void *shim;       /* IsoShimTerminal — demux casts it back */
    bool registered;  /* live in the global multiplexer set */
    /* parser control channel reached EOF (or the ui input side closed):
       suppress its fds from future polls. leaving a HUP fd in poll makes
       the multiplexer return instantly forever and spin a full core */
    bool peer_closed;
    /* mux-thread references: the multiplexer snapshots bridges under
       g_mux_lock and keeps using them (and their fds) across poll and
       event processing. unregister waits for refs to drop before the
       owner closes the fds and frees the bridge — without this, closing
       a tab/pane while the mux was polling that bridge freed the struct
       under the mux thread (ASan use-after-free in iso_mux_main). */
    int refs;
} IsoInputBridge;
static bool iso_input_bridge_start(IsoInputBridge *bridge, IsoClient *client, void *shim);
static void iso_mux_unregister(IsoInputBridge *bridge);


typedef struct IsoShimTerminal {
    IsoClient client;
    IsoViewState view;
    IsoInputBridge *bridge;
    bool spawned;
    /* transient event state written by the bridge thread, read by the ui
       thread — all access under the mutex. payloads use destructive-read
       semantics exactly like termcore's event slots */
    pthread_mutex_t event_lock;
    uint32_t pending_events;
    /* shadow of the last header-published color state the ui was told
       about — the control-channel event is a hint, but the authoritative
       copy is the seqlocked frame itself; comparing on every take closes
       the race where the hint arrives before the ui is ready to listen */
    uint8_t seen_palette[256 * 3];
    uint8_t seen_fg[3];
    uint8_t seen_bg[3];
    int colors_seen_valid;
    char title[256];
    uint32_t title_stamp;
    uint8_t osc52_targets;
    char *osc52_text;
    size_t osc52_length;
    char *notification_text;
    size_t notification_length;
    /* latched image event: the memfd holds payload bytes (kitty) or RGBA
       pixels (sixel); consumed one-shot exactly like termcore's slots */
    int image_fd;
    int pending_image_fd;
    IsoImageEvent pending_image;
    uint32_t image_id;
    uint8_t image_flags;
    uint32_t image_width;
    uint32_t image_height;
    /* scrollback conversion cache: cells are vended as pointers into this
       single-line buffer, refilled when the requested line changes. the
       ui consumes scrollback strictly line-by-line (copy/search/selection
       all scan linearly), so one line of cache suffices — documented
       constraint, not a coincidence */
    TermCell scrollback_line[ISO_LAYOUT_COLUMNS];
    int scrollback_line_index;
    /* cache validation metadata: the logical index alone is not enough —
       the wire ring may overwrite the same logical row after new output
       (epoch changes) or the conversion width may change on resize */
    uint32_t scrollback_line_epoch;
    uint32_t scrollback_line_slot;
    uint32_t scrollback_line_frame;
    uint16_t scrollback_line_columns;
} IsoShimTerminal;

static IsoShimTerminal *iso_shim(TermTerminal *terminal)
{
    return (IsoShimTerminal *)(void *)terminal;
}

/* the public api marks read accessors const, but the shim's frame cache is
   a lazily-updated mirror of the parser's published state — logically a
   read, physically a cache write. the casts below only ever drop const to
   update that cache, never to alter terminal semantics. the warning is
   suppressed locally because the alternation is the entire point */
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wcast-qual"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-qual"
#endif
#define ISO_CACHE(shim_ptr) ((IsoShimTerminal *)(void *)(uintptr_t)(const void *)(shim_ptr))

/* spawn parameters are process-wide in the isolated build: the ui sets
   them once at startup (shell resolution happens in sdl_platform) */
static const char *g_iso_parser_path = NULL;

void iso_shim_configure(const char *parser_path)
{
    g_iso_parser_path = parser_path;
}

/* the shell command the parser executes — the integration wrapper when
   shell integration is enabled, the bare shell otherwise. set once at
   startup before the first terminal is created */
static const char *g_iso_shell_command = NULL;
void iso_shim_set_shell_command(const char *command)
{
    g_iso_shell_command = command;
}

/* per-terminal command override: the ui sets this immediately before
   term_new when a session must run a specific command (script argument,
   session restore). consumed by the next spawn — terminals are created
   serially on the ui thread, so a simple handoff is race-free */
static const char *g_iso_next_command = NULL;
static const char *g_iso_next_cwd = NULL;
/* adopt preset: when control_fd >= 0 the next term_new adopts these fds
   instead of spawning — set by the detach/merge handoff receiver */
static int g_iso_adopt_control_fd = -1;
static int g_iso_adopt_shm_fd = -1;
static pid_t g_iso_adopt_child = -1;
static uint16_t g_iso_adopt_columns = 0;
static uint16_t g_iso_adopt_rows = 0;
void iso_shim_set_adopt(int control_fd, int shm_fd, pid_t child,
                        uint16_t columns, uint16_t rows)
{
    g_iso_adopt_control_fd = control_fd;
    g_iso_adopt_shm_fd = shm_fd;
    g_iso_adopt_child = child;
    g_iso_adopt_columns = columns;
    g_iso_adopt_rows = rows;
}

void iso_shim_discard_adopt(void)
{
    if (g_iso_adopt_control_fd >= 0) close(g_iso_adopt_control_fd);
    if (g_iso_adopt_shm_fd >= 0) close(g_iso_adopt_shm_fd);
    g_iso_adopt_control_fd = g_iso_adopt_shm_fd = -1;
    g_iso_adopt_child = -1;
}

/* The three cell arrays dominate allocation traffic when opening and
   closing tabs. Keep only cleared storage, never a session, fd or client.
   The UI expires this slot even if there is no further user input. */
static IsoViewState spare_view;

void iso_shim_drop_view(void)
{
    iso_view_destroy(&spare_view);
}

bool iso_shim_recycle_view(void *terminal)
{
    if (terminal == NULL) return false;
    IsoViewState *view = &iso_shim(terminal)->view;
    size_t n = view->capacity;
    if (n == 0 || n > 512u * 1024u / (sizeof(TermCell) + 2u * sizeof(IsoCell))) return false;
    iso_shim_drop_view();
    memset(view->shadow, 0, n * sizeof(*view->shadow));
    memset(view->raw, 0, n * sizeof(*view->raw));
    memset(view->scratch, 0, n * sizeof(*view->scratch));
    spare_view = (IsoViewState){.capacity = n, .shadow = view->shadow,
                                .raw = view->raw, .scratch = view->scratch};
    *view = (IsoViewState){0};
    return true;
}

static bool init_session_view(IsoShimTerminal *shim, const TermConfig *config)
{
    size_t n = (size_t)config->columns * config->rows;
    if (n > spare_view.capacity || spare_view.capacity > n * 2u)
        return iso_view_init(&shim->view, &shim->client, config->columns, config->rows);
    shim->view = spare_view;
    spare_view = (IsoViewState){0};
    shim->view.client = &shim->client;
    shim->view.columns = config->columns;
    shim->view.rows = config->rows;
    return true;
}
/* once the ui is seccomp-confined it cannot fork — parser spawning must be
   delegated to the session broker, which the ui wires up at startup */
static void *g_iso_broker = NULL;
void iso_shim_set_broker(void *broker)
{
    g_iso_broker = broker;
}
void iso_shim_set_next_command(const char *command, const char *working_directory)
{
    g_iso_next_command = command;
    g_iso_next_cwd = working_directory;
}

TermTerminal *term_new(const TermConfig *config, TermError *error_out)
{
    if (error_out != NULL) *error_out = TERM_ERROR_NONE;
    if (config == NULL || config->columns == 0 || config->rows == 0) {
        if (error_out != NULL) *error_out = TERM_ERROR_INVALID_CONFIG;
        return NULL;
    }
    IsoShimTerminal *shim = calloc(1, sizeof(IsoShimTerminal));
    if (shim == NULL) {
        if (error_out != NULL) *error_out = TERM_ERROR_ALLOCATION;
        return NULL;
    }
    const char *shell = g_iso_next_command != NULL ? g_iso_next_command : g_iso_shell_command;
    if (shell == NULL) shell = getenv("SHELL");
    if (shell == NULL) shell = "/bin/sh";
    const char *cwd = g_iso_next_cwd;
    g_iso_next_command = NULL;
    g_iso_next_cwd = NULL;
    const char *parser = g_iso_parser_path != NULL ? g_iso_parser_path : "niatemu-parser";
    bool spawned = false;
    if (g_iso_adopt_control_fd >= 0) {
        /* cross-window migration: the parser already runs elsewhere and its
           fds arrived by handoff — adopt them exactly like a broker spawn */
        int control_fd = g_iso_adopt_control_fd;
        int shm_fd = g_iso_adopt_shm_fd;
        pid_t child = g_iso_adopt_child;
        uint16_t adopt_columns = g_iso_adopt_columns;
        uint16_t adopt_rows = g_iso_adopt_rows;
        g_iso_adopt_control_fd = -1;
        g_iso_adopt_shm_fd = -1;
        g_iso_adopt_child = -1;
        if (adopt_columns == 0) adopt_columns = config->columns;
        if (adopt_rows == 0) adopt_rows = config->rows;
        spawned = iso_client_adopt(&shim->client, control_fd, shm_fd, child,
                                   adopt_columns, adopt_rows);
    } else if (g_iso_broker != NULL) {
        /* post-sandbox operation: the broker forks on our behalf and passes
           the control+shm fds back — the ui never needs fork/exec */
        int control_fd = -1, shm_fd = -1;
        pid_t child = -1;
        if (session_broker_spawn_parser((SessionBroker *)g_iso_broker, config->columns, config->rows,
                                        cwd, shell, &control_fd, &shm_fd, &child)) {
            spawned = iso_client_adopt(&shim->client, control_fd, shm_fd, child,
                                       config->columns, config->rows);
            if (!spawned) fprintf(stderr, "iso: adopt failed cols=%u rows=%u\n", config->columns, config->rows);
        } else {
            fprintf(stderr, "iso: broker spawn_parser failed cols=%u rows=%u shell=%s\n",
                    config->columns, config->rows, shell != NULL ? shell : "(null)");
        }
    } else {
        spawned = iso_client_spawn(&shim->client, parser, config->columns, config->rows, shell, cwd);
    }
    if (!spawned) {
        fprintf(stderr, "iso: client spawn failed for shell '%.60s'\n", shell);
        free(shim);
        if (error_out != NULL) *error_out = TERM_ERROR_ALLOCATION;
        return NULL;
    }
    if (!init_session_view(shim, config)) {
        fprintf(stderr, "iso: view init failed (parser map timeout?)\n");
        iso_client_destroy(&shim->client);
        free(shim);
        if (error_out != NULL) *error_out = TERM_ERROR_ALLOCATION;
        return NULL;
    }
    pthread_mutex_init(&shim->event_lock, NULL);
    shim->image_fd = -1;
    shim->pending_image_fd = -1;
    shim->bridge = calloc(1, sizeof(IsoInputBridge));
    if (shim->bridge == NULL || !iso_input_bridge_start(shim->bridge, &shim->client, shim)) {
        free(shim->bridge);
        pthread_mutex_destroy(&shim->event_lock);
        iso_view_destroy(&shim->view);
        iso_client_destroy(&shim->client);
        free(shim);
        if (error_out != NULL) *error_out = TERM_ERROR_ALLOCATION;
        return NULL;
    }
    (void)iso_view_refresh(&shim->view);
    shim->scrollback_line_index = -1;
    shim->spawned = true;
    return (TermTerminal *)shim;
}

void term_free(TermTerminal *terminal)
{
    if (terminal == NULL) return;
    IsoShimTerminal *shim = iso_shim(terminal);
    if (shim->bridge != NULL) {
        /* unregister first — the multiplexer stops touching the fds before
           they close, so no poll ever observes a recycled descriptor */
        if (shim->bridge->registered) iso_mux_unregister(shim->bridge);
        close(shim->bridge->ui_fd);
        close(shim->bridge->pair_fd);
        free(shim->bridge);
    }
    /* No mux snapshot can still be writing the event slots or their lock. */
    if (shim->image_fd >= 0) close(shim->image_fd);
    if (shim->pending_image_fd >= 0) close(shim->pending_image_fd);
    free(shim->osc52_text);
    free(shim->notification_text);
    pthread_mutex_destroy(&shim->event_lock);
    iso_view_destroy(&shim->view);
    iso_client_destroy(&shim->client);
    free(shim);
}

/* the parser owns feeding — bytes written here are the ones the ui read
   from the pty in the legacy architecture. in the isolated build there is
   no pty in this process, so this should never be called; treat it as a
   no-op rather than a crash because a few startup paths feed initial
   state unconditionally */
size_t term_write(TermTerminal *terminal, const uint8_t *bytes, size_t length)
{
    /* in the isolated build the only term_write consumer is session
       restore — keyboard input reaches the parser through the pty. bytes
       go to the parser's state machine via the replay channel, chunked
       to the frame size limit */
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    if (shim == NULL || shim->client.control_fd < 0 || length == 0) return length;
    size_t sent_total = 0;
    while (sent_total < length) {
        size_t chunk = length - sent_total;
        if (chunk > 60000) chunk = 60000;
        uint8_t header[5];
        header[0] = ISO_MSG_REPLAY;
        uint32_t len32 = (uint32_t)chunk;
        memcpy(header + 1, &len32, sizeof(len32));
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wcast-qual"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-qual"
#endif
        struct iovec iov[2] = {
            {.iov_base = header, .iov_len = sizeof(header)},
            /* gather-write references the caller's buffer directly — posix
               iov_base is void* though sendmsg never writes through it */
            {.iov_base = (void *)(bytes + sent_total), .iov_len = chunk},
        };
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
        struct msghdr message = {.msg_iov = iov, .msg_iovlen = 2};
        ssize_t sent;
        do {
            sent = sendmsg(shim->client.control_fd, &message, MSG_NOSIGNAL);
        } while (sent < 0 && errno == EINTR);
        if (sent <= 0) break;
        sent_total += chunk;
    }
    return sent_total;
}

bool term_resize(TermTerminal *terminal, uint16_t columns, uint16_t rows)
{
    if (terminal == NULL) return false;
    IsoShimTerminal *shim = iso_shim(terminal);
    return iso_client_resize(&shim->client, columns, rows);
}

static void iso_refresh_if_needed(IsoShimTerminal *shim)
{
    /* cheap: the frame copy only happens when the frame counter advanced —
       iso_view_refresh internally re-reads the seqlock each time. the
       control channel is exclusively owned by the multiplexer thread —
       reading it here would steal event packets from the demultiplexer */
    (void)iso_view_refresh(&shim->view);
}

uint16_t term_columns(const TermTerminal *terminal)
{
    if (terminal == NULL) return 0;
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    iso_refresh_if_needed(shim);
    return shim->view.columns;
}

uint16_t term_rows(const TermTerminal *terminal)
{
    if (terminal == NULL) return 0;
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    iso_refresh_if_needed(shim);
    return shim->view.rows;
}

TermCellPoint term_cursor(const TermTerminal *terminal)
{
    TermCellPoint point = {0, 0};
    if (terminal == NULL) return point;
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    iso_refresh_if_needed(shim);
    const IsoHeader *header = iso_client_header((IsoClient *)(void *)(uintptr_t)(const void *)&shim->client);
    if (header != NULL) {
        point.row = header->cursor_row;
        point.column = header->cursor_column;
    }
    return point;
}

bool term_wrap_pending(const TermTerminal *terminal)
{
    (void)terminal;
    return false; /* not yet exported by the protocol — rendering unaffected */
}

const TermCell *term_view_cell_at(const TermTerminal *terminal, uint16_t row, uint16_t column, uint16_t scroll_offset)
{
    if (terminal == NULL) return NULL;
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    /* per-cell path: must never reallocate the shadow family under the
       caller — renderers hold earlier cell_at pointers while issuing more
       cell_at calls. geometry changes are applied by the full refresh in
       the top-level accessors (term_columns/rows/cursor/...) before the
       next draw pass starts */
    (void)iso_view_refresh_cell(&shim->view);
    if (scroll_offset != 0) {
        /* mirror termcore semantics exactly: the view window slides up
           into the scrollback ring by scroll_offset lines */
        uint16_t scrollback_count = term_scrollback_count(terminal);
        if (scroll_offset > scrollback_count) return NULL;
        int32_t total_lines = (int32_t)scrollback_count + shim->view.rows;
        int32_t source = total_lines - shim->view.rows - scroll_offset + row;
        if (source < 0) return NULL;
        if (source < (int32_t)scrollback_count) {
            return term_scrollback_cell_at(terminal, (uint16_t)source, column);
        }
        return iso_view_cell_at(&shim->view, (uint16_t)(source - (int32_t)scrollback_count), column, 0);
    }
    return iso_view_cell_at(&shim->view, row, column, scroll_offset);
}

const TermCell *term_cell_at(const TermTerminal *terminal, uint16_t row, uint16_t column)
{
    return term_view_cell_at(terminal, row, column, 0);
}

const TermCell *term_row_cells(const TermTerminal *terminal, uint16_t row, uint16_t *columns_out)
{
    if (terminal == NULL) return NULL;
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    /* term_view_from_terminal refreshes at the frame boundary. Don't pull
       in a different generation between row comparison and painting. */
    if (row >= shim->view.rows || shim->view.shadow == NULL || shim->view.columns == 0) return NULL;
    if (columns_out != NULL) *columns_out = shim->view.columns;
    return &shim->view.shadow[(size_t)row * shim->view.columns];
}

/* resolve one scrollback cell's iso record: the line cache is contiguous
   with the ring row it was converted from */
static const IsoCell *iso_shim_scrollback_iso(IsoShimTerminal *shim, const TermCell *cell)
{
    if (shim->scrollback_line_index < 0) return NULL;
    if (cell < shim->scrollback_line || cell >= shim->scrollback_line + ISO_LAYOUT_COLUMNS) return NULL;
    if (shim->client.base == NULL || shim->client.base == MAP_FAILED) return NULL;
    size_t column = (size_t)(cell - shim->scrollback_line);
    const IsoCell *row = (const IsoCell *)(shim->client.base + ISO_SCROLLBACK_OFF)
        + (size_t)shim->scrollback_line_slot * ISO_LAYOUT_COLUMNS;
    return &row[column];
}

size_t term_cell_grapheme(const TermTerminal *terminal, const TermCell *cell, uint32_t *scalars_out, size_t capacity)
{
    if (terminal == NULL || cell == NULL) return 0;
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    /* scrollback cells: resolve through the ring row — the parser interns
       multi-scalar sequences there exactly like the visible region */
    const IsoCell *iso = iso_shim_scrollback_iso(shim, cell);
    if (iso != NULL) {
        if (iso->grapheme_off == 0u || capacity == 0) {
            if (capacity != 0) scalars_out[0] = cell->scalar;
            return capacity != 0 ? 1 : 0;
        }
        const char *text = iso_client_string(&shim->client, iso->grapheme_off);
        if (text == NULL) {
            scalars_out[0] = cell->scalar;
            return 1;
        }
        size_t count = 0;
        size_t remaining = ISO_STRING_REGION_BYTES - iso->grapheme_off;
        const char *p = text;
        while (count < capacity && remaining > 0 && *p != '\0') {
            size_t consumed = 0;
            uint32_t scalar = iso_utf8_decode(p, remaining, &consumed);
            if (consumed == 0) break;
            scalars_out[count++] = scalar;
            p += consumed;
            remaining -= consumed;
        }
        if (count == 0) { scalars_out[0] = cell->scalar; return 1; }
        return count;
    }
    return iso_view_grapheme(&shim->view, cell, scalars_out, capacity);
}

const char *term_cell_hyperlink(const TermTerminal *terminal, const TermCell *cell)
{
    /* visible cells: the parser already publishes each cell's hyperlink as
       an interned string — resolve through the same shadow/raw index pairing
       the grapheme provider uses. scrollback cells carry no hyperlink data
       yet (ring rows are published without string offsets) — a documented
       protocol gap, not silent corruption: links simply don't resolve when
       scrolled away */
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    if (cell == NULL) return NULL;
    const IsoCell *iso = iso_shim_scrollback_iso(shim, cell);
    if (iso != NULL) {
        if (iso->hyperlink_off == 0u) return NULL;
        return iso_client_string(&shim->client, iso->hyperlink_off);
    }
    const IsoViewState *state = &shim->view;
    if (cell < state->shadow) return NULL;
    size_t index = (size_t)(cell - state->shadow);
    if (index >= (size_t)state->columns * state->rows) return NULL;
    uint32_t off = state->raw[index].hyperlink_off;
    if (off == 0u) return NULL;
    return iso_client_string(state->client, off);
}

/* A handoff can arrive after the old window consumed the title event.
   Derive title changes from a stable frame and keep a bounded local copy
   while the parser reuses the shared string pool for the next frame. */
static bool refresh_title(IsoShimTerminal *shim, const IsoHeader *header)
{
    uint32_t stamp = header->seqlock_hi;
    if (stamp == shim->title_stamp) return false;
    __sync_synchronize();
    uint32_t offset = header->title_off;
    char title[sizeof(shim->title)] = {0};
    if (offset > 0 && offset < ISO_STRING_REGION_BYTES && offset < header->string_region_used) {
        size_t length = ISO_STRING_REGION_BYTES - offset;
        if (length >= sizeof(title)) length = sizeof(title) - 1u;
        memcpy(title, shim->client.base + ISO_STRINGS_OFF + offset, length);
    }
    __sync_synchronize();
    if (stamp != header->seqlock_lo) return false;
    shim->title_stamp = stamp;
    if (strcmp(shim->title, title) == 0) return false;
    memcpy(shim->title, title, sizeof(title));
    return true;
}

uint32_t term_take_events(TermTerminal *terminal)
{
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    pthread_mutex_lock(&shim->event_lock);
    uint32_t events = shim->pending_events;
    shim->pending_events = 0;
    /* Transfer a whole event to the UI. A later mux arrival must not
       change the id, size or bytes during a decode of the current one. */
    if ((events & TERM_EVENT_IMAGE) != 0) {
        if (shim->image_fd >= 0) close(shim->image_fd);
        shim->image_fd = shim->pending_image_fd;
        shim->pending_image_fd = -1;
        shim->image_id = shim->pending_image.image_id;
        shim->image_flags = shim->pending_image.flags;
        shim->image_width = shim->pending_image.width;
        shim->image_height = shim->pending_image.height;
    }
    /* color propagation must not depend on the transient event message
       surviving every startup race: the seqlocked frame always carries
       the authoritative palette, so treat any divergence as a color
       change even if the hint was never seen */
    const IsoHeader *header = iso_client_header((IsoClient *)(void *)(uintptr_t)(const void *)&shim->client);
    if (header != NULL) {
        if (refresh_title(shim, header)) events |= TERM_EVENT_TITLE_CHANGED;
        if (!shim->colors_seen_valid ||
            memcmp(shim->seen_palette, header->palette, sizeof(shim->seen_palette)) != 0 ||
            memcmp(shim->seen_fg, header->default_fg, 3) != 0 ||
            memcmp(shim->seen_bg, header->default_bg, 3) != 0) {
            memcpy(shim->seen_palette, header->palette, sizeof(shim->seen_palette));
            memcpy(shim->seen_fg, header->default_fg, 3);
            memcpy(shim->seen_bg, header->default_bg, 3);
            shim->colors_seen_valid = 1;
            events |= TERM_EVENT_COLOR_CHANGED;
        }
    }
    pthread_mutex_unlock(&shim->event_lock);
    return events;
}

uint8_t term_osc52_targets(const TermTerminal *terminal)
{
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    pthread_mutex_lock((pthread_mutex_t *)&shim->event_lock);
    uint8_t targets = shim->osc52_targets;
    pthread_mutex_unlock((pthread_mutex_t *)&shim->event_lock);
    return targets;
}
size_t term_notification_copy_text(const TermTerminal *terminal, char *destination, size_t capacity)
{
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    pthread_mutex_lock((pthread_mutex_t *)&shim->event_lock);
    size_t length = shim->notification_length;
    if (destination != NULL && capacity != 0 && shim->notification_text != NULL) {
        size_t copy = length < capacity - 1 ? length : capacity - 1;
        memcpy(destination, shim->notification_text, copy);
        destination[copy] = '\0';
    }
    pthread_mutex_unlock((pthread_mutex_t *)&shim->event_lock);
    return length;
}
size_t term_working_directory_copy(const TermTerminal *terminal, char *destination, size_t capacity)
{
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    if (shim == NULL || shim->view.client == NULL || shim->view.client->base == NULL) {
        if (capacity != 0 && destination != NULL) destination[0] = '\0';
        return 0;
    }
    const IsoHeader *header = (const IsoHeader *)shim->view.client->base;
    if (header->magic != ISO_MAGIC || header->working_directory_off == 0) {
        if (capacity != 0 && destination != NULL) destination[0] = '\0';
        return 0;
    }
    const char *text = iso_client_string(shim->view.client, header->working_directory_off);
    if (text == NULL) {
        if (capacity != 0 && destination != NULL) destination[0] = '\0';
        return 0;
    }
    size_t length = strnlen(text, 4096);
    if (destination != NULL && capacity != 0) {
        size_t copy = length < capacity - 1 ? length : capacity - 1;
        memcpy(destination, text, copy);
        destination[copy] = '\0';
    }
    return length;
}
size_t term_osc52_copy_text(const TermTerminal *terminal, char *destination, size_t capacity)
{
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    pthread_mutex_lock((pthread_mutex_t *)&shim->event_lock);
    size_t length = shim->osc52_length;
    if (destination != NULL && capacity != 0 && shim->osc52_text != NULL) {
        size_t copy = length < capacity - 1 ? length : capacity - 1;
        memcpy(destination, shim->osc52_text, copy);
        destination[copy] = '\0';
    }
    pthread_mutex_unlock((pthread_mutex_t *)&shim->event_lock);
    return length;
}

/* the parser writes responses straight to its own pty — there is never
   anything for the ui to forward */
size_t term_take_output(TermTerminal *terminal, uint8_t *destination, size_t capacity)
{
    (void)terminal; (void)destination; (void)capacity;
    return 0;
}

uint16_t term_scrollback_count(const TermTerminal *terminal)
{
    if (terminal == NULL) return 0;
    const IsoHeader *header = iso_client_header((IsoClient *)(void *)(uintptr_t)(const void *)&((const IsoShimTerminal *)terminal)->client);
    return header != NULL ? (uint16_t)(header->scrollback_count > 65535u ? 65535u : header->scrollback_count) : 0;
}

uint32_t term_scrollback_epoch(const TermTerminal *terminal)
{
    if (terminal == NULL) return 0;
    const IsoHeader *header = iso_client_header((IsoClient *)(void *)(uintptr_t)(const void *)&((const IsoShimTerminal *)terminal)->client);
    return header != NULL ? header->scrollback_epoch : 0;
}
uint16_t term_prompt_mark_count(const TermTerminal *terminal)
{
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    if (shim == NULL || shim->view.client == NULL || shim->view.client->base == NULL) return 0;
    const IsoHeader *header = (const IsoHeader *)shim->view.client->base;
    if (header->magic != ISO_MAGIC) return 0;
    return header->prompt_mark_count;
}
uint32_t term_prompt_mark(const TermTerminal *terminal, uint16_t index)
{
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    if (shim == NULL || shim->view.client == NULL || shim->view.client->base == NULL) return 0;
    const IsoHeader *header = (const IsoHeader *)shim->view.client->base;
    if (header->magic != ISO_MAGIC || index >= header->prompt_mark_count) return 0;
    return header->prompt_marks[index];
}
bool term_last_command_output_range(const TermTerminal *terminal, uint32_t *start_row, uint32_t *end_row)
{
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    if (shim == NULL || shim->view.client == NULL || shim->view.client->base == NULL) return false;
    const IsoHeader *header = (const IsoHeader *)shim->view.client->base;
    if (header->magic != ISO_MAGIC || header->last_command_valid == 0) return false;
    if (start_row != NULL) *start_row = header->last_output_row;
    if (end_row != NULL) *end_row = header->last_finish_row;
    return true;
}

const TermCell *term_scrollback_cell_at(const TermTerminal *terminal, uint16_t line_index, uint16_t column)
{
    if (terminal == NULL || column >= ISO_LAYOUT_COLUMNS) return NULL;
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    const IsoHeader *header = iso_client_header((IsoClient *)(void *)(uintptr_t)(const void *)&shim->client);
    if (header == NULL || header->magic != ISO_MAGIC) return NULL;
    if (line_index >= header->scrollback_count || line_index >= ISO_SCROLLBACK_ROWS) return NULL;
    /* the wire scrollback region is a ring: logical index 0 (oldest) sits
       at header->scrollback_start, incrementing modulo the ring capacity */
    uint32_t ring_start = header->scrollback_start % ISO_SCROLLBACK_ROWS;
    uint32_t slot = (ring_start + line_index) % ISO_SCROLLBACK_ROWS;
    /* convert only the live terminal width: the wire stride is the fixed
       layout cap (512), but an 80-column session reads the first 80 cells —
       converting all 512 per scrollback line made search, selection copy
       and scrollback paging ~6x more expensive under ASan than needed. the
       tail is cleared so stale cells from a previously cached wider line
       can never leak through. */
    uint16_t live_columns = header->columns < ISO_LAYOUT_COLUMNS
        ? header->columns : (uint16_t)ISO_LAYOUT_COLUMNS;
    if ((int)line_index != shim->scrollback_line_index ||
        shim->scrollback_line_epoch != header->scrollback_epoch ||
        shim->scrollback_line_frame != header->frame_counter ||
        shim->scrollback_line_slot != slot ||
        shim->scrollback_line_columns != live_columns) {
        /* convert the whole line in one pass — reads are direct from the
           shared segment. tearing can produce transient wrong glyphs but
           never memory-unsafe access: bounds are layout constants */
        IsoClient *client = (IsoClient *)(void *)(uintptr_t)(const void *)&shim->client;
        if (client->base == NULL || client->base == MAP_FAILED) return NULL;
        const IsoCell *source = (const IsoCell *)(void *)(uintptr_t)(const void *)(client->base + ISO_SCROLLBACK_OFF)
            + (size_t)slot * ISO_LAYOUT_COLUMNS;
        for (uint16_t index = 0; index < live_columns; index++) {
            TermCell *out = &shim->scrollback_line[index];
            const IsoCell *in = &source[index];
            out->scalar = in->scalar;
            out->width = in->width;
            out->continuation = in->continuation != 0;
            out->drawn = in->scalar != 0 || in->grapheme_off != 0u;
            out->attrs = in->attrs;
            out->hyperlink = 0;
            out->foreground = in->foreground;
            out->background = in->background;
        }
        if (live_columns < ISO_LAYOUT_COLUMNS) {
            memset(&shim->scrollback_line[live_columns], 0,
                   (size_t)(ISO_LAYOUT_COLUMNS - live_columns) * sizeof(TermCell));
        }
        shim->scrollback_line_index = (int)line_index;
        shim->scrollback_line_epoch = header->scrollback_epoch;
        shim->scrollback_line_frame = header->frame_counter;
        shim->scrollback_line_slot = slot;
        shim->scrollback_line_columns = live_columns;
    }
    return &shim->scrollback_line[column];
}

static size_t iso_copy_range(const TermTerminal *terminal, uint32_t, uint16_t, uint32_t, uint16_t, bool, uint8_t *, size_t);
size_t term_line_copy_text(const TermTerminal *terminal, uint32_t line_index,
                            uint8_t *destination, size_t capacity)
{
    /* one logical line, full width, trailing blanks trimmed — exactly what
       iso_copy_range produces for a single-row stream copy */
    if (terminal == NULL) return 0;
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    if (shim == NULL) return 0;
    return iso_copy_range(terminal, line_index, 0, line_index, (uint16_t)(shim->view.columns - 1),
                          false, destination, capacity);
}

/* image transport: bulk bytes arrive in a memfd passed over the control
   channel; placements are republished per frame in the shared segment */
size_t term_image_placement_count(const TermTerminal *terminal)
{
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    if (shim == NULL || shim->view.client == NULL || shim->view.client->base == NULL) return 0;
    const IsoHeader *header = (const IsoHeader *)shim->view.client->base;
    if (header->magic != ISO_MAGIC) return 0;
    uint16_t count = header->placement_count;
    return count < ISO_MAX_PLACEMENTS ? count : ISO_MAX_PLACEMENTS;
}
bool term_image_is_placed(const TermTerminal *terminal, uint32_t image_id)
{
    /* Retain on racing publication. Only a stable absence may evict a
       decoded image, since its original payload is no longer available. */
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    if (shim == NULL || shim->client.base == NULL || shim->client.base == MAP_FAILED) return true;
    const IsoHeader *header = (const IsoHeader *)shim->client.base;
    uint32_t stamp = header->seqlock_hi;
    __sync_synchronize();
    const IsoPlacement *placements = (const IsoPlacement *)(shim->client.base + ISO_PLACEMENTS_OFF);
    size_t count = term_image_placement_count(terminal);
    for (size_t i = 0; i < count; i++)
        if (placements[i].image_id == image_id) return true;
    __sync_synchronize();
    return stamp != header->seqlock_lo;
}
bool term_image_placement_at(const TermTerminal *terminal, size_t index, TermImagePlacementInfo *out)
{
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    if (shim == NULL || shim->view.client == NULL || shim->view.client->base == NULL || out == NULL) return false;
    const IsoHeader *header = (const IsoHeader *)shim->view.client->base;
    if (header->magic != ISO_MAGIC || index >= header->placement_count || index >= ISO_MAX_PLACEMENTS) return false;
    const IsoPlacement *placements = (const IsoPlacement *)((const char *)shim->view.client->base + ISO_PLACEMENTS_OFF);
    const IsoPlacement *source = &placements[index];
    out->logical_row = source->logical_row;
    out->column = source->column;
    out->rows_span = source->rows_span;
    out->cols_span = source->cols_span;
    out->image_id = source->image_id;
    out->span_pending = source->span_pending != 0;
    return true;
}
bool term_image_set_span(TermTerminal *terminal, uint32_t image_id, uint16_t rows_span, uint16_t cols_span)
{
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    if (shim == NULL || shim->client.control_fd < 0) return false;
    uint8_t packet[5 + 8];
    packet[0] = ISO_MSG_SET_SPAN;
    uint32_t len32 = 8;
    memcpy(packet + 1, &len32, 4);
    memcpy(packet + 5, &image_id, 4);
    memcpy(packet + 5 + 4, &rows_span, 2);
    memcpy(packet + 5 + 6, &cols_span, 2);
    ssize_t sent = send(shim->client.control_fd, packet, sizeof(packet), MSG_DONTWAIT | MSG_NOSIGNAL);
    return sent == (ssize_t)sizeof(packet);
}
uint32_t term_image_event_id(const TermTerminal *terminal)
{
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    pthread_mutex_lock((pthread_mutex_t *)&shim->event_lock);
    uint32_t id = shim->image_fd >= 0 ? shim->image_id : 0;
    pthread_mutex_unlock((pthread_mutex_t *)&shim->event_lock);
    return id;
}
unsigned term_progress_state(const TermTerminal *terminal)
{
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    if (shim == NULL || shim->view.client == NULL || shim->view.client->base == NULL) return 0;
    const IsoHeader *header = (const IsoHeader *)shim->view.client->base;
    if (header->magic != ISO_MAGIC) return 0;
    return header->progress_state;
}
unsigned term_progress_value(const TermTerminal *terminal)
{
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    if (shim == NULL || shim->view.client == NULL || shim->view.client->base == NULL) return 0;
    const IsoHeader *header = (const IsoHeader *)shim->view.client->base;
    if (header->magic != ISO_MAGIC) return 0;
    return header->progress_value;
}
bool term_image_event_direct(const TermTerminal *terminal)
{
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    pthread_mutex_lock((pthread_mutex_t *)&shim->event_lock);
    bool direct = shim->image_fd >= 0 && (shim->image_flags & 1u) != 0;
    pthread_mutex_unlock((pthread_mutex_t *)&shim->event_lock);
    return direct;
}
/* payload bytes live in the latched memfd — the file size IS the length */
static ssize_t iso_shim_image_length(IsoShimTerminal *shim)
{
    if (shim->image_fd < 0) return -1;
    struct stat st;
    if (fstat(shim->image_fd, &st) != 0) return -1;
    return (ssize_t)st.st_size;
}
size_t term_image_copy_payload(const TermTerminal *terminal, char *destination, size_t capacity)
{
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    pthread_mutex_lock((pthread_mutex_t *)&shim->event_lock);
    ssize_t length = iso_shim_image_length(shim);
    if ((shim->image_flags & 2u) != 0) length = -1; /* sixel: pixels, not payload */
    if (length >= 0 && destination != NULL && capacity != 0) {
        off_t end = (off_t)length < (off_t)(capacity - 1) ? (off_t)length : (off_t)(capacity - 1);
        ssize_t got = pread(shim->image_fd, destination, (size_t)end, 0);
        if (got < 0) got = 0;
        destination[got] = '\0';
        length = got;
    }
    pthread_mutex_unlock((pthread_mutex_t *)&shim->event_lock);
    return length > 0 ? (size_t)length : 0;
}
void term_image_payload_release(TermTerminal *terminal)
{
    if (terminal == NULL) return;
    IsoShimTerminal *shim = iso_shim(terminal);
    if (shim->image_fd >= 0) close(shim->image_fd);
    shim->image_fd = -1;
}
size_t term_image_payload_length(const TermTerminal *terminal)
{
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    pthread_mutex_lock((pthread_mutex_t *)&shim->event_lock);
    ssize_t length = iso_shim_image_length(shim);
    if ((shim->image_flags & 2u) != 0) length = -1;
    pthread_mutex_unlock((pthread_mutex_t *)&shim->event_lock);
    return length > 0 ? (size_t)length : 0;
}
bool term_image_event_sixel(const TermTerminal *terminal)
{
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    pthread_mutex_lock((pthread_mutex_t *)&shim->event_lock);
    bool sixel = shim->image_fd >= 0 && (shim->image_flags & 2u) != 0;
    pthread_mutex_unlock((pthread_mutex_t *)&shim->event_lock);
    return sixel;
}
uint8_t *term_sixel_take_rgba(TermTerminal *terminal, int *width, int *height)
{
    /* ownership transfer exactly like termcore: the pixels leave the
       terminal — a second take returns nothing */
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    if (width != NULL) *width = 0;
    if (height != NULL) *height = 0;
    pthread_mutex_lock(&shim->event_lock);
    uint8_t *result = NULL;
    if (shim->image_fd >= 0 && (shim->image_flags & 2u) != 0) {
        ssize_t length = iso_shim_image_length(shim);
        size_t expected = (size_t)shim->image_width * (size_t)shim->image_height * 4u;
        if (shim->image_width <= 4096u && shim->image_height <= 4096u &&
            length > 0 && (size_t)length == expected) {
            result = malloc((size_t)length);
            if (result != NULL) {
                ssize_t got = pread(shim->image_fd, result, (size_t)length, 0);
                if (got != length) {
                    free(result);
                    result = NULL;
                } else {
                    if (width != NULL) *width = (int)shim->image_width;
                    if (height != NULL) *height = (int)shim->image_height;
                }
            }
        }
        /* consume regardless of outcome — matches termcore's destructive take */
        close(shim->image_fd);
        shim->image_fd = -1;
    }
    pthread_mutex_unlock(&shim->event_lock);
    return result;
}

bool term_logical_row_wrapped(const TermTerminal *terminal, uint32_t row)
{
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    if (shim == NULL || shim->view.client == NULL || shim->view.client->base == NULL) return false;
    const IsoHeader *header = (const IsoHeader *)shim->view.client->base;
    if (header->magic != ISO_MAGIC) return false;
    uint16_t scrollback_count = term_scrollback_count(terminal);
    if (row < scrollback_count) {
        if (row >= 1024) return false;
        return (header->scrollback_wrapped[row / 8] & (uint8_t)(1u << (row % 8))) != 0;
    }
    uint32_t visible = row - scrollback_count;
    if (visible >= 256) return false;
    return (header->visible_wrapped[visible / 8] & (uint8_t)(1u << (visible % 8))) != 0;
}
/* logical cell access mirroring termcore: logical rows span the scrollback
   ring followed by the visible screen */
static const TermCell *iso_logical_cell_at(const TermTerminal *terminal, uint32_t row, uint16_t column)
{
    uint16_t scrollback_count = term_scrollback_count(terminal);
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    if (row < scrollback_count) {
        return term_scrollback_cell_at(terminal, (uint16_t)row, column);
    }
    uint32_t visible = row - scrollback_count;
    if (visible >= shim->view.rows) return NULL;
    return iso_view_cell_at(&shim->view, (uint16_t)visible, column, 0);
}

/* copy logic transcribed from termcore so selection text is byte-identical
   to the legacy build — only the cell access primitives differ */
static size_t iso_copy_range(const TermTerminal *terminal,
                             uint32_t start_row, uint16_t start_column,
                             uint32_t end_row, uint16_t end_column,
                             bool rectangular,
                             uint8_t *destination, size_t capacity)
{
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    uint16_t columns = shim->view.columns;
    if (start_column >= columns || end_column >= columns) return 0;
    uint32_t total = (uint32_t)term_scrollback_count(terminal) + shim->view.rows;
    if (start_row >= total || end_row >= total) return 0;
    if (start_row > end_row) {
        uint32_t swap = start_row; start_row = end_row; end_row = swap;
    }
    if (rectangular && start_column > end_column) {
        uint16_t swap = start_column; start_column = end_column; end_column = swap;
    }
    size_t required = 0;
    for (uint32_t row = start_row; row <= end_row; row++) {
        uint16_t first = rectangular || row == start_row ? start_column : 0;
        uint16_t last = rectangular || row == end_row ? end_column : (uint16_t)(columns - 1);
        uint16_t used_last = first;
        bool any = false;
        for (uint32_t column = first; column <= last; column++) {
            const TermCell *cell = iso_logical_cell_at(terminal, row, (uint16_t)column);
            if (cell == NULL || cell->continuation) continue;
            if (cell->scalar != ' ' && cell->scalar != 0) {
                used_last = (uint16_t)column;
                any = true;
            }
        }
        for (uint32_t column = first; any && column <= last && column <= used_last; column++) {
            const TermCell *cell = iso_logical_cell_at(terminal, row, (uint16_t)column);
            if (cell == NULL || cell->continuation) continue;
            uint32_t scalars[16];
            size_t scalar_count = term_cell_grapheme(terminal, cell, scalars, 16);
            for (size_t scalar_index = 0; scalar_index < scalar_count; scalar_index++) {
                uint8_t encoded[4];
                size_t length = term_utf8_encode(scalars[scalar_index], encoded);
                if (destination != NULL && required + length < capacity) {
                    memcpy(destination + required, encoded, length);
                }
                required += length;
            }
        }
        /* rectangular copies always break lines; stream copies join
           soft-wrapped rows exactly like termcore */
        if (row != end_row && (rectangular || !term_logical_row_wrapped(terminal, row))) {
            if (destination != NULL && required < capacity) {
                destination[required] = '\n';
            }
            required += 1u;
        }
        if (row == UINT32_MAX) break;
    }
    if (destination != NULL && capacity != 0) {
        destination[required < capacity ? required : capacity - 1] = '\0';
    }
    return required;
}

size_t term_logical_copy_rectangular(const TermTerminal *terminal,
                                     uint32_t top_row, uint16_t left_column,
                                     uint32_t bottom_row, uint16_t right_column,
                                     uint8_t *destination, size_t capacity)
{
    if (terminal == NULL) return 0;
    return iso_copy_range(terminal, top_row, left_column, bottom_row, right_column, true, destination, capacity);
}
size_t term_logical_copy_text(const TermTerminal *terminal,
                               uint32_t start_row, uint16_t start_column,
                               uint32_t end_row, uint16_t end_column,
                               uint8_t *destination, size_t capacity)
{
    if (terminal == NULL) return 0;
    return iso_copy_range(terminal, start_row, start_column, end_row, end_column, false, destination, capacity);
}
size_t term_view_copy_text(const TermTerminal *terminal, uint16_t scroll_offset,
                           uint16_t start_row, uint16_t start_column,
                           uint16_t end_row, uint16_t end_column,
                           uint8_t *destination, size_t capacity)
{
    if (terminal == NULL) return 0;
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    if (start_row >= shim->view.rows || end_row >= shim->view.rows) return 0;
    /* translate view rows through the scroll window into logical rows */
    uint16_t scrollback_count = term_scrollback_count(terminal);
    int32_t base = (int32_t)scrollback_count - scroll_offset;
    if (base + start_row < 0 || base + end_row < 0) return 0;
    return iso_copy_range(terminal, (uint32_t)(base + start_row), start_column,
                          (uint32_t)(base + end_row), end_column, false, destination, capacity);
}

TermMode term_modes(const TermTerminal *terminal)
{
    if (terminal == NULL) return 0;
    const IsoHeader *header = iso_client_header((IsoClient *)(void *)(uintptr_t)(const void *)&((const IsoShimTerminal *)terminal)->client);
    return header != NULL ? (TermMode)header->modes : 0;
}

unsigned term_kitty_keyboard_flags(const TermTerminal *terminal)
{
    if (terminal == NULL) return 0;
    const IsoHeader *header = iso_client_header((IsoClient *)(void *)(uintptr_t)(const void *)&((const IsoShimTerminal *)terminal)->client);
    return header != NULL ? header->kitty_keyboard_flags : 0;
}

void term_set_color_scheme_dark(TermTerminal *terminal, bool dark)
{
    /* initial-color negotiation is a spawn-time concern in the isolated
       build — runtime switching is ui-side theming only */
    (void)terminal; (void)dark;
}

bool term_synchronized_output(const TermTerminal *terminal)
{
    /* DEC private mode 2026 is published in the header modes replica; the
       UI suppresses present() while it is set so an application's update
       transaction lands atomically instead of flashing intermediate frames.
       this used to be stubbed to false — iso builds tore/ flickered under
       every neovim/vim/tmux style synchronized repaint */
    if (terminal == NULL) return false;
    const IsoHeader *header = iso_client_header((IsoClient *)(void *)(uintptr_t)(const void *)(&((const IsoShimTerminal *)terminal)->client));
    return header != NULL && (((TermMode)header->modes) & TERM_MODE_SYNCHRONIZED_OUTPUT) != 0;
}

static uint8_t iso_key_field(const TermTerminal *terminal, unsigned category, int which)
{
    if (terminal == NULL || category >= 8) return 0;
    const IsoHeader *header = iso_client_header((IsoClient *)(void *)(uintptr_t)(const void *)&((const IsoShimTerminal *)terminal)->client);
    if (header == NULL) return 0;
    if (which == 0) return header->modify_key_modes[category];
    if (which == 1) return header->modify_key_ignore[category];
    return header->format_key_modes[category];
}

int term_modify_key_mode(const TermTerminal *terminal, unsigned category)
{
    return (int)(int8_t)iso_key_field(terminal, category, 0);
}
unsigned term_modify_key_ignore(const TermTerminal *terminal, unsigned category)
{
    return (unsigned)iso_key_field(terminal, category, 1);
}
unsigned term_format_key_mode(const TermTerminal *terminal, unsigned category)
{
    return (unsigned)iso_key_field(terminal, category, 2);
}
unsigned term_modify_other_keys(const TermTerminal *terminal)
{
    if (terminal == NULL) return 0;
    const IsoHeader *header = iso_client_header((IsoClient *)(void *)(uintptr_t)(const void *)&((const IsoShimTerminal *)terminal)->client);
    return header != NULL ? header->modify_other_keys : 0;
}
unsigned term_modify_other_keys_ignore(const TermTerminal *terminal)
{
    if (terminal == NULL) return 0;
    const IsoHeader *header = iso_client_header((IsoClient *)(void *)(uintptr_t)(const void *)&((const IsoShimTerminal *)terminal)->client);
    return header != NULL ? header->modify_other_keys_ignore : 0;
}
unsigned term_format_other_keys(const TermTerminal *terminal)
{
    if (terminal == NULL) return 0;
    const IsoHeader *header = iso_client_header((IsoClient *)(void *)(uintptr_t)(const void *)&((const IsoShimTerminal *)terminal)->client);
    return header != NULL ? header->format_other_keys : 0;
}

TermScreen term_screen(const TermTerminal *terminal)
{
    if (terminal == NULL) return TERM_SCREEN_NORMAL;
    const IsoHeader *header = iso_client_header((IsoClient *)(void *)(uintptr_t)(const void *)&((const IsoShimTerminal *)terminal)->client);
    return header != NULL && header->screen_is_alternate != 0 ? TERM_SCREEN_ALTERNATE : TERM_SCREEN_NORMAL;
}

TermCursorStyle term_cursor_style(const TermTerminal *terminal)
{
    if (terminal == NULL) return TERM_CURSOR_BLOCK;
    const IsoHeader *header = iso_client_header((IsoClient *)(void *)(uintptr_t)(const void *)&((const IsoShimTerminal *)terminal)->client);
    return header != NULL ? (TermCursorStyle)header->cursor_style : TERM_CURSOR_BLOCK;
}

bool term_cursor_blink(const TermTerminal *terminal)
{
    if (terminal == NULL) return false;
    const IsoHeader *header = iso_client_header((IsoClient *)(void *)(uintptr_t)(const void *)&((const IsoShimTerminal *)terminal)->client);
    return header != NULL && header->cursor_blink != 0;
}

const char *term_title(const TermTerminal *terminal)
{
    if (terminal == NULL) return "";
    return ISO_CACHE(terminal)->title;
}

void term_set_initial_colors(TermTerminal *terminal, const uint8_t foreground[3], const uint8_t background[3],
                             const uint8_t (*palette16)[3])
{
    /* forward the theme to the parser over the control channel — without
       this the parser publishes termcore's compiled-in black background
       and every default-colored cell renders black-on-black */
    if (terminal == NULL || foreground == NULL || background == NULL) return;
    IsoShimTerminal *shim = (IsoShimTerminal *)terminal;
    int fd = shim->client.control_fd;
    if (fd < 0) return;
    uint8_t frame[5 + 6 + 48] = {0};
    frame[0] = ISO_MSG_INITIAL_COLORS;
    uint32_t length = 6 + 48;
    memcpy(frame + 1, &length, sizeof(length));
    memcpy(frame + 5, foreground, 3);
    memcpy(frame + 8, background, 3);
    if (palette16 != NULL) memcpy(frame + 11, palette16, 48);
    (void)send(fd, frame, sizeof(frame), MSG_DONTWAIT | MSG_NOSIGNAL);
}

void term_copy_palette(const TermTerminal *terminal, uint8_t (*palette)[3])
{
    if (terminal == NULL || palette == NULL) return;
    const IsoHeader *header = iso_client_header((IsoClient *)(void *)(uintptr_t)(const void *)&((const IsoShimTerminal *)terminal)->client);
    if (header == NULL) return;
    memcpy(palette, header->palette, sizeof(uint8_t) * 256 * 3);
}

void term_default_color_rgb(const TermTerminal *terminal, bool foreground, uint8_t rgb[3])
{
    if (terminal == NULL || rgb == NULL) return;
    const IsoHeader *header = iso_client_header((IsoClient *)(void *)(uintptr_t)(const void *)&((const IsoShimTerminal *)terminal)->client);
    if (header == NULL) return;
    const uint8_t *source = foreground ? header->default_fg : header->default_bg;
    memcpy(rgb, source, 3);
}

void term_cursor_color_rgb(const TermTerminal *terminal, uint8_t rgb[3])
{
    if (terminal == NULL || rgb == NULL) return;
    const IsoHeader *header = iso_client_header((IsoClient *)(void *)(uintptr_t)(const void *)&((const IsoShimTerminal *)terminal)->client);
    if (header == NULL) return;
    memcpy(rgb, header->cursor_rgb, 3);
}

bool iso_shim_child_alive(void *terminal)
{
    if (terminal == NULL) return false;
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    /* the parser is not a direct child of the ui (the broker forks it),
       so waitpid is meaningless here. parser death is instead visible as
       end-of-stream on the control channel: the kernel closes every fd of
       a dead process, and a socketpair peer sees that as eof/hup. during
       the spawn handshake the fd is already connected, so there is no
       false-positive window */
    int fd = shim->client.control_fd;
    if (fd < 0) return false;
    struct pollfd probe = {.fd = fd, .events = POLLIN};
    int ready;
    do {
        ready = poll(&probe, 1, 0);
    } while (ready < 0 && errno == EINTR);
    if (ready <= 0) return true; /* no data pending, peer alive */
    if ((probe.revents & (POLLHUP | POLLERR)) != 0) return false;
    if ((probe.revents & POLLIN) != 0) {
        /* data or eof — distinguish with a peek: 0 means the peer is gone */
        uint8_t byte;
        ssize_t got = recv(fd, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
        if (got == 0) return false;
    }
    return true;
}

bool term_validate_invariants(const TermTerminal *terminal)
{
    /* the parser process validates its own invariants in a memory-safe
       heap — the shim's invariant is simply that the child lives */
    if (terminal == NULL) return false;
    IsoShimTerminal *shim = ISO_CACHE(terminal);
    return iso_client_alive(&shim->client);
}

#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

/* --- input multiplexer ------------------------------------------------------
   one thread for every terminal. the ui sandbox denies clone/fork, so a
   per-terminal thread can never start once confinement is active — the
   initial terminal is created pre-sandbox and starts this thread, which
   then lives for the process lifetime and multiplexes all parsers. a
   self-pipe signals set changes; dead bridges are closed by the
   multiplexer itself so no fd disappears under a live poll */

#define ISO_MUX_MAX 64
static pthread_mutex_t g_mux_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_mux_released = PTHREAD_COND_INITIALIZER;
static IsoInputBridge *g_mux_bridges[ISO_MUX_MAX];
static int g_mux_count = 0;
static int g_mux_pipe[2] = {-1, -1};
static pthread_t g_mux_thread;
static bool g_mux_started = false;

static void iso_mux_signal(void)
{
    if (g_mux_pipe[1] >= 0) {
        uint8_t byte = 1;
        /* best-effort wakeup: the byte content is irrelevant, and a full or
           closed pipe simply means the mux thread is already awake or gone */
        ssize_t written = write(g_mux_pipe[1], &byte, 1);
        (void)written;
    }
}

/* demux one control-channel packet into the shim — shared by all terminals */
static void iso_mux_control_message(IsoInputBridge *bridge, const uint8_t *packet, ssize_t got, int attached_fd)
{
    if (got < 5) { if (attached_fd >= 0) close(attached_fd); return; }
    uint8_t opcode = packet[0];
    uint32_t length = 0;
    memcpy(&length, packet + 1, sizeof(length));
    if ((size_t)got != 5 + length) { if (attached_fd >= 0) close(attached_fd); return; }
    IsoShimTerminal *shim = bridge->shim;
    if (opcode == ISO_MSG_WAKEUP) {
        /* pure edge-trigger hint — dropping under backpressure is correct */
        ssize_t mirrored = send(bridge->pair_fd, packet, 1, MSG_DONTWAIT | MSG_NOSIGNAL);
        (void)mirrored;
    } else if (opcode == ISO_MSG_EVENT_BELL) {
        pthread_mutex_lock(&shim->event_lock);
        shim->pending_events |= TERM_EVENT_BELL;
        pthread_mutex_unlock(&shim->event_lock);
    } else if (opcode == ISO_MSG_EVENT_OVERFLOW) {
        pthread_mutex_lock(&shim->event_lock);
        shim->pending_events |= TERM_EVENT_OUTPUT_OVERFLOW;
        pthread_mutex_unlock(&shim->event_lock);
    } else if (opcode == ISO_MSG_EVENT_STATE && length == 4) {
        uint32_t mask = 0;
        memcpy(&mask, packet + 5, sizeof(mask));
        pthread_mutex_lock(&shim->event_lock);
        shim->pending_events |= mask;
        pthread_mutex_unlock(&shim->event_lock);
    } else if (opcode == ISO_MSG_EVENT_OSC52 && length >= 1) {
        char *copy = malloc(length);
        if (copy != NULL) {
            memcpy(copy, packet + 6, length - 1);
            copy[length - 1] = '\0';
            pthread_mutex_lock(&shim->event_lock);
            free(shim->osc52_text);
            shim->osc52_text = copy;
            shim->osc52_length = length - 1;
            shim->osc52_targets = packet[5];
            shim->pending_events |= TERM_EVENT_OSC52;
            pthread_mutex_unlock(&shim->event_lock);
        }
    } else if (opcode == ISO_MSG_EVENT_NOTIFICATION) {
        char *copy = malloc(length + 1);
        if (copy != NULL) {
            memcpy(copy, packet + 5, length);
            copy[length] = '\0';
            pthread_mutex_lock(&shim->event_lock);
            free(shim->notification_text);
            shim->notification_text = copy;
            shim->notification_length = length;
            shim->pending_events |= TERM_EVENT_NOTIFICATION;
            pthread_mutex_unlock(&shim->event_lock);
        }
    } else if (opcode == ISO_MSG_EVENT_IMAGE && length == sizeof(IsoImageEvent)) {
        IsoImageEvent meta;
        memcpy(&meta, packet + 5, sizeof(meta));
        pthread_mutex_lock(&shim->event_lock);
        if (shim->pending_image_fd >= 0) close(shim->pending_image_fd);
        shim->pending_image_fd = attached_fd;
        shim->pending_image = meta;
        if (attached_fd >= 0) shim->pending_events |= TERM_EVENT_IMAGE;
        pthread_mutex_unlock(&shim->event_lock);
        attached_fd = -1;
    }
    if (attached_fd >= 0) close(attached_fd);
}

static void iso_mux_release_snapshot(IsoInputBridge **snapshot, int count)
{
    pthread_mutex_lock(&g_mux_lock);
    for (int i = 0; i < count; i++) {
        if (snapshot[i]->refs > 0) snapshot[i]->refs--;
    }
    pthread_cond_broadcast(&g_mux_released);
    pthread_mutex_unlock(&g_mux_lock);
}

static void *iso_mux_main(void *opaque)
{
    (void)opaque;
    uint8_t buffer[1024];
    for (;;) {
        /* snapshot the bridge set and pin every bridge with a reference:
           owners may unregister concurrently and wait for refs to drain
           before closing fds and freeing the struct */
        pthread_mutex_lock(&g_mux_lock);
        int count = 0;
        IsoInputBridge *snapshot[ISO_MUX_MAX];
        for (int i = 0; i < g_mux_count; i++) {
            IsoInputBridge *candidate = g_mux_bridges[i];
            if (!candidate->registered || candidate->peer_closed) continue;
            snapshot[count++] = candidate;
            candidate->refs++;
        }
        pthread_mutex_unlock(&g_mux_lock);

        struct pollfd fds[1 + ISO_MUX_MAX * 2];
        fds[0].fd = g_mux_pipe[0];
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        int n = 1;
        for (int i = 0; i < count; i++) {
            fds[n].fd = snapshot[i]->pair_fd;
            fds[n].events = POLLIN;
            fds[n].revents = 0;
            n++;
            fds[n].fd = iso_client_poll_fd(snapshot[i]->client);
            fds[n].events = POLLIN;
            fds[n].revents = 0;
            n++;
        }
        int ready = poll(fds, (nfds_t)n, -1);
        if (ready < 0) {
            int saved_errno = errno;
            iso_mux_release_snapshot(snapshot, count);
            if (saved_errno != EINTR) {
                /* transient poll failure (e.g. fd exhausted): back off
                   briefly rather than spinning at 100% cpu */
                struct timespec delay = {.tv_sec = 0, .tv_nsec = 10000000L};
                nanosleep(&delay, NULL);
            }
            continue;
        }
        if ((fds[0].revents & POLLIN) != 0) {
            uint8_t drain[64];
            ssize_t drained = read(g_mux_pipe[0], drain, sizeof(drain));
            (void)drained;
            iso_mux_release_snapshot(snapshot, count);
            continue; /* rebuild the set */
        }
        int index = 1;
        for (int i = 0; i < count; i++) {
            IsoInputBridge *bridge = snapshot[i];
            int pair_revents = fds[index].revents;
            int control_revents = fds[index + 1].revents;
            index += 2;
            /* skip bridges unregistered since the snapshot */
            pthread_mutex_lock(&g_mux_lock);
            bool live = bridge->registered && !bridge->peer_closed;
            pthread_mutex_unlock(&g_mux_lock);
            if (!live) continue;

            if ((control_revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
                uint8_t packet[65536 + 8];
                char ancillary[CMSG_SPACE(sizeof(int))];
                struct iovec iov = {.iov_base = packet, .iov_len = sizeof(packet)};
                struct msghdr message = {.msg_iov = &iov, .msg_iovlen = 1,
                                         .msg_control = ancillary, .msg_controllen = sizeof(ancillary)};
                ssize_t got = recvmsg(iso_client_poll_fd(bridge->client), &message, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
                int attached_fd = -1;
                if (got >= 0) {
                    struct cmsghdr *cmsg = CMSG_FIRSTHDR(&message);
                    if (cmsg != NULL && cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS &&
                        cmsg->cmsg_len >= CMSG_LEN(sizeof(int))) {
                        /* Ancillary padding may fit an additional fd. Only
                           the first one can belong to an image payload. */
                        size_t bytes = cmsg->cmsg_len - CMSG_LEN(0);
                        for (size_t off = 0; off + sizeof(int) <= bytes; off += sizeof(int)) {
                            int received;
                            memcpy(&received, CMSG_DATA(cmsg) + off, sizeof(received));
                            if (off == 0) attached_fd = received;
                            else close(received);
                        }
                    }
                    iso_mux_control_message(bridge, packet, got, attached_fd);
                }
                if (got == 0 || (got < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                    /* The parser is gone. Drop the HUP descriptor from
                       future polls after closing any ancillary fds. */
                    pthread_mutex_lock(&g_mux_lock);
                    bridge->peer_closed = true;
                    pthread_mutex_unlock(&g_mux_lock);
                    /* A silent shell may exit without a final frame. Wake
                       the UI once so it can observe EOF even when idle. */
                    uint8_t wake = 0;
                    (void)send(bridge->pair_fd, &wake, 1, MSG_DONTWAIT | MSG_NOSIGNAL);
                    continue;
                }
            }
            if ((pair_revents & (POLLIN | POLLHUP)) != 0) {
                ssize_t got = read(bridge->pair_fd, buffer, sizeof(buffer));
                if (got > 0) {
                    (void)iso_client_input(bridge->client, buffer, (size_t)got);
                } else if (got == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                    pthread_mutex_lock(&g_mux_lock);
                    bridge->peer_closed = true;
                    pthread_mutex_unlock(&g_mux_lock);
                }
            }
        }
        iso_mux_release_snapshot(snapshot, count);
    }
    return NULL;
}

static bool iso_mux_register(IsoInputBridge *bridge)
{
    pthread_mutex_lock(&g_mux_lock);
    if (g_mux_count >= ISO_MUX_MAX) {
        pthread_mutex_unlock(&g_mux_lock);
        return false;
    }
    if (!g_mux_started) {
        /* first registration happens with the initial terminal, before the
           ui sandbox exists — the only moment a thread can ever be created */
        if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, g_mux_pipe) != 0) {
            pthread_mutex_unlock(&g_mux_lock);
            return false;
        }
        if (pthread_create(&g_mux_thread, NULL, iso_mux_main, NULL) != 0) {
            close(g_mux_pipe[0]);
            close(g_mux_pipe[1]);
            g_mux_pipe[0] = -1;
            g_mux_pipe[1] = -1;
            pthread_mutex_unlock(&g_mux_lock);
            return false;
        }
        g_mux_started = true;
    }
    g_mux_bridges[g_mux_count++] = bridge;
    bridge->registered = true;
    pthread_mutex_unlock(&g_mux_lock);
    iso_mux_signal();
    return true;
}

static void iso_mux_unregister(IsoInputBridge *bridge)
{
    pthread_mutex_lock(&g_mux_lock);
    bridge->registered = false;
    for (int i = 0; i < g_mux_count; i++) {
        if (g_mux_bridges[i] == bridge) {
            g_mux_bridges[i] = g_mux_bridges[--g_mux_count];
            break;
        }
    }
    pthread_mutex_unlock(&g_mux_lock);
    /* wake the mux out of poll so it drops its snapshot references, then
       wait until it is no longer touching this bridge or its fds */
    iso_mux_signal();
    pthread_mutex_lock(&g_mux_lock);
    while (bridge->refs > 0) {
        pthread_cond_wait(&g_mux_released, &g_mux_lock);
    }
    pthread_mutex_unlock(&g_mux_lock);
}

static bool iso_input_bridge_start(IsoInputBridge *bridge, IsoClient *client, void *shim)
{
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0) return false;
    bridge->ui_fd = pair[0];
    bridge->pair_fd = pair[1];
    bridge->client = client;
    bridge->shim = shim;
    bridge->registered = false;
    bridge->peer_closed = false;
    bridge->refs = 0;
    if (!iso_mux_register(bridge)) {
        close(pair[0]);
        close(pair[1]);
        return false;
    }
    return true;
}

/* the bridge ui_fd is the ui input sink. returns -1 when unavailable */
int iso_shim_input_fd(void *terminal)
{
    if (terminal == NULL) return -1;
    IsoShimTerminal *shim = (IsoShimTerminal *)terminal;
    return shim->bridge != NULL ? shim->bridge->ui_fd : -1;
}

/* frame-counter accessor for the ui pump loop: increases whenever the
   parser published something new — the iso build's readability analog */
int iso_shim_poll_fd(void *terminal)
{
    if (terminal == NULL) return -1;
    IsoShimTerminal *shim = (IsoShimTerminal *)terminal;
    return iso_client_poll_fd(&shim->client);
}

/* parser pid accessor: in the isolated build this is the session's
   child-death token — when the parser dies the session is over */
pid_t iso_shim_child_pid(void *terminal)
{
    if (terminal == NULL) return -1;
    IsoShimTerminal *shim = (IsoShimTerminal *)terminal;
    return shim->client.child;
}

bool iso_shim_begin_handoff(void *terminal, int *control_fd_out, int *shm_fd_out,
                            pid_t *child_out, uint16_t *columns_out, uint16_t *rows_out)
{
    if (terminal == NULL) return false;
    IsoShimTerminal *shim = (IsoShimTerminal *)terminal;
    if (shim->client.control_fd < 0 || shim->client.shm_fd < 0) return false;
    if (shim->bridge == NULL || !shim->bridge->registered) return false;
    iso_mux_unregister(shim->bridge);
    if (control_fd_out != NULL) *control_fd_out = shim->client.control_fd;
    if (shm_fd_out != NULL) *shm_fd_out = shim->client.shm_fd;
    if (child_out != NULL) *child_out = shim->client.child;
    if (columns_out != NULL) *columns_out = (uint16_t)shim->view.columns;
    if (rows_out != NULL) *rows_out = (uint16_t)shim->view.rows;
    return true;
}

void iso_shim_finish_handoff(void *terminal, bool transferred)
{
    IsoShimTerminal *shim = iso_shim(terminal);
    if (transferred) {
        /* The adopter is responsible for stopping the parser now. */
        shim->client.child = -1;
    } else {
        /* The UI thread just vacated this mux slot. */
        (void)iso_mux_register(shim->bridge);
    }
}
