#define _GNU_SOURCE
#include "isolation/iso_client.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <alloca.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static size_t iso_segment_size_for(uint16_t columns, uint16_t rows)
{
    /* fixed-layout segment — see iso_protocol.h ISO_LAYOUT_* notes */
    (void)columns; (void)rows;
    return sizeof(IsoHeader) +
           (size_t)ISO_LAYOUT_COLUMNS * ISO_LAYOUT_ROWS * sizeof(IsoCell) +
           (size_t)ISO_SCROLLBACK_ROWS * ISO_LAYOUT_COLUMNS * sizeof(IsoCell) +
           ISO_STRING_REGION_BYTES + ISO_PLACEMENTS_BYTES + 4096u;
}

bool iso_client_spawn(IsoClient *client, const char *parser_path,
                      uint16_t columns, uint16_t rows, const char *shell, const char *cwd)
{
    memset(client, 0, sizeof(*client));
    client->control_fd = -1;
    client->shm_fd = -1;
    client->child = -1;
    client->shm_fd = memfd_create("niatemu-iso", 0);
    if (client->shm_fd < 0) { fprintf(stderr, "iso: memfd_create failed: %s\n", strerror(errno)); return false; }
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair) != 0) {
        fprintf(stderr, "iso: socketpair failed: %s\n", strerror(errno));
        close(client->shm_fd);
        client->shm_fd = -1;
        return false;
    }
    pid_t child = fork();
    if (child == 0) {
        /* ignored dispositions survive exec: never hand the parser an
           inherited SIGCHLD=SIG_IGN (e.g. when this ui was broker-spawned) */
        (void)signal(SIGCHLD, SIG_DFL);
        char cfd[16], sfd[16], cols[8], rws[8];
        snprintf(cfd, sizeof(cfd), "%d", pair[1]);
        snprintf(sfd, sizeof(sfd), "%d", client->shm_fd);
        snprintf(cols, sizeof(cols), "%u", (unsigned)columns);
        snprintf(rws, sizeof(rws), "%u", (unsigned)rows);
        /* the parser inherits exactly two fds beyond stdio; both must
           survive exec, so drop cloexec if the sockets API set it */
        (void)fcntl(pair[1], F_SETFD, 0);
        (void)fcntl(client->shm_fd, F_SETFD, 0);
        execl(parser_path, parser_path, cfd, sfd, cols, rws, shell, cwd, (char *)NULL);
        _exit(127);
    }
    close(pair[1]);
    if (child < 0) {
        fprintf(stderr, "iso: fork failed: %s\n", strerror(errno));
        close(pair[0]);
        close(client->shm_fd);
        client->shm_fd = -1;
        return false;
    }
    client->child = child;
    client->owns_child = true; /* we forked it: ours to reap in destroy */
    client->control_fd = pair[0];
    client->segment_size = iso_segment_size_for(columns, rows);
    /* the parser truncates the segment itself; wait for the header to
       appear rather than racing it */
    client->base = MAP_FAILED;
    return true;
}

static bool iso_client_map(IsoClient *client)
{
    if (client->base != MAP_FAILED && client->base != NULL) return true;
    /* the segment only exists at full size once the parser has truncated
       it; retry briefly at startup */
    /* generous under load: fil-c runtime startup + truncation must finish first */
    for (int attempt = 0; attempt < 500; attempt++) {
        struct stat st;
        if (fstat(client->shm_fd, &st) != 0) {
            /* the fd is closed or invalid — this is never the startup race
               (a stolen/inert client after a handoff, or a use-after-release
               access). retrying would just stall the caller for seconds */
            return false;
        }
        if (st.st_size >= (off_t)client->segment_size) {
            client->base = mmap(NULL, client->segment_size, PROT_READ, MAP_SHARED, client->shm_fd, 0);
            return client->base != MAP_FAILED;
        }
        usleep(10000);
    }
    return false;
}

/* client->base is an mmap() result — page-aligned by the posix contract,
   so every struct view onto it is aligned by construction; -Wcast-align
   cannot see through the uint8_t* storage type */
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wcast-align"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-align"
#endif
const IsoHeader *iso_client_header(IsoClient *client)
{
    if (!iso_client_map(client)) return NULL;
    return (const IsoHeader *)client->base;
}

/* seqlock read of the two counters: consistent when both are equal and
   even. the counters are independent 32-bit stores which are atomic on
   every supported platform, and the writer increments lo before and hi
   after with full barriers */
static bool iso_seqlock_stable(const IsoHeader *header, uint32_t *lo_out)
{
    for (int retry = 0; retry < 8; retry++) {
        uint32_t lo = header->seqlock_lo;
        __sync_synchronize();
        uint32_t hi = header->seqlock_hi;
        /* two-counter seqlock: lo increments at write start, hi at write
           end — equality is itself the stable condition (during a write
           lo is ahead). parity games are unnecessary with this scheme */
        if (lo == hi && lo != 0) {
            *lo_out = lo;
            return true;
        }
    }
    return false;
}

bool iso_client_read_frame(IsoClient *client, IsoCell *out, size_t cell_capacity)
{
    const IsoHeader *header = iso_client_header(client);
    if (header == NULL || header->magic != ISO_MAGIC) return false;
    size_t needed = (size_t)header->columns * (size_t)header->rows;
    if (needed > cell_capacity) return false;
    uint32_t stamp;
    if (!iso_seqlock_stable(header, &stamp)) return false;
    /* the shared layout uses a fixed stride (ISO_LAYOUT_COLUMNS) while the
       output buffer is densely packed at the live width — copy row by row */
    const IsoCell *cells = (const IsoCell *)(client->base + header->cell_region_off);
    uint16_t live_columns = header->columns;
    uint16_t live_rows = header->rows;
    if ((size_t)live_columns * live_rows > cell_capacity) return false;
    for (uint16_t row = 0; row < live_rows; row++) {
        memcpy(out + (size_t)row * live_columns,
               cells + (size_t)row * ISO_LAYOUT_COLUMNS,
               (size_t)live_columns * sizeof(IsoCell));
    }
    __sync_synchronize();
    /* verify no write overlapped the copy */
    uint32_t after = header->seqlock_hi;
    return after == stamp;
}

const char *iso_client_string(IsoClient *client, uint32_t offset)
{
    const IsoHeader *header = iso_client_header(client);
    if (header == NULL || offset == 0 || offset >= header->string_region_used) return NULL;
    return (const char *)(client->base + header->string_region_off + offset);
}

bool iso_client_input(IsoClient *client, const uint8_t *bytes, size_t length)
{
    if (client->control_fd < 0 || length == 0 || length > 65536u) return false;
    /* seqpacket: one packet per message — a partial frame can never
       reach the parser, so framing cannot desync */
    uint8_t header[5];
    header[0] = ISO_MSG_INPUT;
    uint32_t len32 = (uint32_t)length;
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
        /* posix iovec predates const-correctness: iov_base is void* even
           though sendmsg never writes through it */
        {.iov_base = (void *)bytes, .iov_len = length},
    };
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
    struct msghdr message = {.msg_iov = iov, .msg_iovlen = 2};
    ssize_t sent;
    do {
        sent = sendmsg(client->control_fd, &message, MSG_NOSIGNAL);
    } while (sent < 0 && errno == EINTR);
    return sent > 0;
}

bool iso_client_resize(IsoClient *client, uint16_t columns, uint16_t rows)
{
    if (client->control_fd < 0) return false;
    /* one packet: opcode + len + payload — atomic under seqpacket */
    uint8_t packet[9];
    packet[0] = ISO_MSG_RESIZE;
    uint32_t len32 = 4;
    memcpy(packet + 1, &len32, sizeof(len32));
    memcpy(packet + 5, &columns, sizeof(columns));
    memcpy(packet + 7, &rows, sizeof(rows));
    ssize_t sent;
    do {
        sent = send(client->control_fd, packet, sizeof(packet), MSG_NOSIGNAL);
    } while (sent < 0 && errno == EINTR);
    return sent == (ssize_t)sizeof(packet);
}

int iso_client_poll_fd(const IsoClient *client)
{
    return client->control_fd;
}

/* drain pending wakeup bytes — they carry no information beyond
   readability, and leaving them would eventually fill the socket buffer */
void iso_client_drain(IsoClient *client)
{
    uint8_t buffer[256];
    for (;;) {
        ssize_t got = recv(client->control_fd, buffer, sizeof(buffer), MSG_DONTWAIT);
        if (got <= 0) break;
        if ((size_t)got < sizeof(buffer)) break;
    }
}

bool iso_client_alive(IsoClient *client)
{
    if (client->child <= 0) return false;
    if (client->owns_child) {
        int status;
        pid_t result;
        do {
            result = waitpid(client->child, &status, WNOHANG);
        } while (result < 0 && errno == EINTR);
        if (result == client->child || (result < 0 && errno == ECHILD)) {
            /* reaped just now, or already reaped earlier: dead either
               way — forget the pid so it can never be probed/signalled
               again after the kernel recycles it */
            client->child = -1;
            return false;
        }
        return result == 0;
    }
    /* not our child (the session broker forked the parser): waitpid can
       only answer ECHILD, which the old code misread as "dead" — every
       adopted parser looked permanently dead. the broker auto-reaps
       (SA_NOCLDWAIT), so existence is the available probe; instant pid
       recycling within one session is not a practical concern, and the
       shim's control-channel EOF probe remains the authoritative check
       on the render path */
    if (kill(client->child, 0) == 0 || errno == EPERM) return true;
    return errno != ESRCH;
}

void iso_client_destroy(IsoClient *client)
{
    if (client->control_fd >= 0) close(client->control_fd);
    client->control_fd = -1;
    /* the parser exits on control-channel eof, but do not rely on it: the
       child is both a resource and a security boundary, so teardown is
       explicit. sigterm first (the parser kills its shell on exit), then
       reap when it is ours — the ui is then the parent and an unreaped
       child is a zombie leak. for adopted parsers the broker parent
       reaps; waiting with waitpid here would spin on ECHILD for a full
       second per tab and then SIGKILL a possibly recycled pid, so poll
       existence briefly instead and never escalate against a pid we do
       not own */
    if (client->child > 0) {
        pid_t child = client->child;
        kill(child, SIGTERM);
        int status;
        if (client->owns_child) {
            bool reaped = false;
            for (int attempt = 0; attempt < 25 && !reaped; attempt++) {
                pid_t result = waitpid(child, &status, WNOHANG);
                if (result == child || (result < 0 && errno == ECHILD)) reaped = true;
                else if (result < 0 && errno != EINTR) reaped = true;
                else {
                    struct timespec tiny = {.tv_sec = 0, .tv_nsec = 20000000L};
                    nanosleep(&tiny, NULL);
                }
            }
            if (!reaped) {
                kill(child, SIGKILL);
                for (;;) {
                    pid_t result = waitpid(child, &status, 0);
                    if (result == child || (result < 0 && errno != EINTR)) break;
                }
            }
        } else {
            for (int attempt = 0; attempt < 25; attempt++) {
                if (kill(child, 0) < 0 && errno == ESRCH) break;
                struct timespec tiny = {.tv_sec = 0, .tv_nsec = 20000000L};
                nanosleep(&tiny, NULL);
            }
        }
        client->child = -1;
    }
    if (client->base != NULL && client->base != MAP_FAILED) {
        munmap(client->base, client->segment_size);
        client->base = NULL;
    }
    if (client->shm_fd >= 0) close(client->shm_fd);
    client->shm_fd = -1;
}

/* --- renderer-facing view provider -------------------------------------- */

/* decode the next utf8 scalar strictly — never advances past end, treats
   malformed input as end-of-string. the utf8 came from the parser process
   over shared memory and is untrusted input even in the ui process. */
uint32_t iso_utf8_decode(const char *bytes, size_t length, size_t *consumed)
{
    if (length == 0) { *consumed = 0; return 0; }
    const uint8_t *u = (const uint8_t *)bytes;
    if (u[0] < 0x80) { *consumed = 1; return u[0]; }
    uint32_t scalar; size_t need;
    if ((u[0] & 0xe0) == 0xc0) { scalar = u[0] & 0x1f; need = 2; }
    else if ((u[0] & 0xf0) == 0xe0) { scalar = u[0] & 0x0f; need = 3; }
    else if ((u[0] & 0xf8) == 0xf0) { scalar = u[0] & 0x07; need = 4; }
    else { *consumed = 0; return 0; }
    if (need > length) { *consumed = 0; return 0; }
    for (size_t i = 1; i < need; i++) {
        if ((u[i] & 0xc0) != 0x80) { *consumed = 0; return 0; }
        scalar = (scalar << 6) | (u[i] & 0x3f);
    }
    if (scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff)) { *consumed = 0; return 0; }
    *consumed = need;
    return scalar;
}

const TermCell *iso_view_cell_at(const void *opaque, uint16_t row, uint16_t column, uint16_t scroll_offset)
{
    const IsoViewState *state = opaque;
    (void)scroll_offset; /* scrollback viewing not yet wired — parser protocol extension */
    if (row >= state->rows || column >= state->columns) return NULL;
    return &state->shadow[(size_t)row * state->columns + column];
}

size_t iso_view_grapheme(const void *opaque, const TermCell *cell, uint32_t *scalars_out, size_t capacity)
{
    const IsoViewState *state = opaque;
    if (cell == NULL || capacity == 0) return 0;
    /* locate the matching raw cell to reach the grapheme string offset */
    size_t index = (size_t)(cell - state->shadow);
    if (cell < state->shadow || index >= (size_t)state->columns * state->rows) {
        scalars_out[0] = cell->scalar;
        return 1;
    }
    const IsoCell *raw = &state->raw[index];
    if (raw->grapheme_off == 0u) {
        scalars_out[0] = cell->scalar;
        return 1;
    }
    const char *text = iso_client_string(state->client, raw->grapheme_off);
    if (text == NULL) { scalars_out[0] = cell->scalar; return 1; }
    /* the string region is bounded — cap the walk at the region size */
    size_t count = 0;
    size_t remaining = ISO_STRING_REGION_BYTES - raw->grapheme_off;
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

bool iso_view_init(IsoViewState *state, IsoClient *client, uint16_t columns, uint16_t rows)
{
    size_t count = (size_t)columns * rows;
    state->shadow = calloc(count, sizeof(TermCell));
    state->raw = calloc(count, sizeof(IsoCell));
    state->scratch = calloc(count, sizeof(IsoCell));
    if (state->shadow == NULL || state->raw == NULL || state->scratch == NULL) {
        free(state->shadow); free(state->raw); free(state->scratch);
        state->shadow = NULL; state->raw = NULL; state->scratch = NULL;
        return false;
    }
    state->client = client;
    state->columns = columns;
    state->rows = rows;
    state->scroll_offset = 0;
    state->refreshed_frame = 0;
    state->has_frame = false;
    state->force_full = false;
    return true;
}

static void iso_convert_cell(TermCell *out, const IsoCell *in)
{
    out->scalar = in->scalar;
    out->width = in->width;
    out->continuation = in->continuation != 0;
    out->drawn = in->scalar != 0 || in->grapheme_off != 0u;
    out->attrs = in->attrs;
    out->hyperlink = 0; /* indices are parser-local — hyperlink ui wiring is a protocol extension */
    out->foreground = in->foreground;
    out->background = in->background;
}

/* one consistent snapshot of the header fields refresh depends on:
   geometry, damage range and the publish counter must all come from the
   same seqlock generation, or a torn mix could convert cells from one
   frame under another frame's damage range */
typedef struct IsoFrameSnapshot {
    uint32_t stamp;
    uint32_t frame_counter;
    uint16_t columns;
    uint16_t rows;
    uint32_t damage_lo; /* inclusive */
    uint32_t damage_hi; /* exclusive; lo == hi means no cell damage */
} IsoFrameSnapshot;

static bool iso_frame_snapshot(const IsoHeader *header, IsoFrameSnapshot *out)
{
    for (int retry = 0; retry < 8; retry++) {
        uint32_t lo = header->seqlock_lo;
        __sync_synchronize();
        uint16_t columns = header->columns;
        uint16_t rows = header->rows;
        uint32_t damage_lo = header->damage_row_lo;
        uint32_t damage_hi = header->damage_row_hi;
        uint32_t counter = header->frame_counter;
        __sync_synchronize();
        uint32_t hi = header->seqlock_hi;
        if (lo == hi && lo != 0) {
            out->stamp = lo;
            out->frame_counter = counter;
            out->columns = columns;
            out->rows = rows;
            out->damage_lo = damage_lo;
            out->damage_hi = damage_hi;
            return true;
        }
    }
    return false;
}

static bool iso_view_refresh_impl(IsoViewState *state, bool allow_resize)
{
    const IsoHeader *header = iso_client_header(state->client);
    if (header == NULL || header->magic != ISO_MAGIC) return false;
    /* counter gate: frame conversion is the dominant cost of any render
       pass and callers arrive once per cell — skip unless the parser
       published. a torn read of the counter is benign: a spurious refresh
       costs one frame copy, a missed one is corrected by the next call.
       the fast path (nothing published) reads only the counter and the
       cached shadow: no fence is needed because no frame data is read.
       the fence belongs on the slow path, before trusting the snapshot —
       callers arrive once per cell, so an unconditional barrier here cost
       tens of thousands of mfences per rendered frame */
    uint32_t published = header->frame_counter;
    if (state->refreshed_frame == published && state->shadow != NULL) return true;
    __sync_synchronize();
    published = header->frame_counter;
    if (state->refreshed_frame == published && state->shadow != NULL) return true;

    /* one consistent generation for geometry + damage + counter */
    IsoFrameSnapshot frame;
    if (!iso_frame_snapshot(header, &frame)) return false;
    if (state->refreshed_frame == frame.frame_counter && state->shadow != NULL) return true;
    if (frame.columns == 0 || frame.rows == 0) return false;
    size_t needed = (size_t)frame.columns * frame.rows;
    size_t have = (size_t)state->columns * state->rows;
    bool geometry_changed = needed != have || state->shadow == NULL ||
                            state->raw == NULL || state->scratch == NULL;
    if (geometry_changed && !allow_resize) {
        /* called from a per-cell accessor while the renderer holds cell
           pointers into the current shadow: reallocating here frees memory
           the renderer still reads (the font-zoom use-after-free ASan
           caught). keep showing the previous frame; the next full refresh
           (term_columns/rows/cursor at the start of the following draw)
           applies the resize between frames */
        return false;
    }
    if (geometry_changed) {
        /* resize the shadow family to match the parser's geometry —
           resize protocol is capped by the fixed segment size, so this
           only shrinks/grows within bounded cost. assign each successful
           realloc immediately: the old code returned false with the old
           pointers still in the struct even after realloc had moved or
           freed them (use-after-free on the next refresh) */
        TermCell *shadow = realloc(state->shadow, needed * sizeof(TermCell));
        if (shadow != NULL) state->shadow = shadow;
        IsoCell *raw = realloc(state->raw, needed * sizeof(IsoCell));
        if (raw != NULL) state->raw = raw;
        IsoCell *scratch = realloc(state->scratch, needed * sizeof(IsoCell));
        if (scratch != NULL) state->scratch = scratch;
        if (shadow == NULL || raw == NULL || scratch == NULL || needed == 0) {
            /* partial resize leaves the three buffers at different sizes,
               and no single geometry is then safe to index all of them
               with — drop them all (dims zero makes cell_at return NULL)
               and let the next refresh reallocate from scratch */
            free(state->shadow); free(state->raw); free(state->scratch);
            state->shadow = NULL; state->raw = NULL; state->scratch = NULL;
            state->columns = 0;
            state->rows = 0;
            state->has_frame = false;
            state->force_full = true;
            return false;
        }
        state->columns = frame.columns;
        state->rows = frame.rows;
        have = needed;
        state->force_full = true; /* grown tail is uninitialised until a full pass */
    }

    bool damage_sane = frame.damage_lo <= frame.damage_hi &&
                       frame.damage_hi <= (uint32_t)frame.rows;
    /* the parser's damage range describes only the transition from the
       immediately previous publish to this one. if this client skipped
       frames (counter jumped by more than one — replay bursts, fast
       output), rows changed by the skipped frames are outside the range
       and would be lost forever, so the differential path is sound only
       for the exactly-next frame; anything else takes the full path */
    bool use_damage = !geometry_changed && !state->force_full && state->has_frame &&
                      state->scratch != NULL && damage_sane &&
                      frame.frame_counter == state->refreshed_frame + 1u;
    if (use_damage && frame.damage_lo == frame.damage_hi) {
        /* parser published without touching any visible cell (colour-only
           or event-only frame): the shadow is already the newest frame */
        state->refreshed_frame = frame.frame_counter;
        return true;
    }
    if (use_damage) {
        /* damage-based differential conversion, in two phases so a torn
           read can never mutate the displayed shadow:
           1. stage only the damaged rows from the segment and re-verify
              the seqlock stamp — a mismatch abandons the refresh with
              shadow/raw untouched (the previous frame stays correct);
           2. convert only cells whose wire bytes actually changed
              (a damaged row from a scroll still differs in few cells,
              and grapheme/hyperlink offset shifts compare unequal and
              are reconverted with their new offsets) */
        const IsoCell *cells = (const IsoCell *)(state->client->base + header->cell_region_off);
        for (uint32_t row = frame.damage_lo; row < frame.damage_hi; row++) {
            memcpy(state->scratch + (size_t)row * frame.columns,
                   cells + (size_t)row * ISO_LAYOUT_COLUMNS,
                   (size_t)frame.columns * sizeof(IsoCell));
        }
        __sync_synchronize();
        if (header->seqlock_hi != frame.stamp) return false;
        for (uint32_t row = frame.damage_lo; row < frame.damage_hi; row++) {
            size_t base_index = (size_t)row * frame.columns;
            bool row_changed = false;
            for (uint16_t column = 0; column < frame.columns; column++) {
                size_t index = base_index + column;
                if (memcmp(&state->scratch[index], &state->raw[index], sizeof(IsoCell)) != 0) {
                    iso_convert_cell(&state->shadow[index], &state->scratch[index]);
                    row_changed = true;
                }
            }
            if (row_changed) {
                memcpy(state->raw + base_index, state->scratch + base_index,
                       (size_t)frame.columns * sizeof(IsoCell));
            }
        }
        state->refreshed_frame = frame.frame_counter;
        state->has_frame = true;
        return true;
    }

    /* full path: first frame, geometry change, forced rebuild, or a
       damage range we cannot trust (insane values from a buggy or
       malicious parser degrade to correct-but-slower, never wrong) */
    size_t cells_count = needed;
    if (cells_count > have) cells_count = have;
    if (!iso_client_read_frame(state->client, state->raw, cells_count)) return false;
    for (size_t i = 0; i < cells_count; i++) {
        iso_convert_cell(&state->shadow[i], &state->raw[i]);
    }
    state->refreshed_frame = frame.frame_counter;
    state->has_frame = true;
    state->force_full = false;
    return true;
}

bool iso_view_refresh(IsoViewState *state)
{
    return iso_view_refresh_impl(state, true);
}

bool iso_view_refresh_cell(IsoViewState *state)
{
    return iso_view_refresh_impl(state, false);
}

TermCellView iso_view_frame(IsoViewState *state)
{
    const IsoHeader *header = iso_client_header(state->client);
    if (header == NULL) {
        TermCellView empty = {0};
        return empty;
    }
    TermCellView view = {
        .opaque = state,
        .cell_at = iso_view_cell_at,
        .grapheme = iso_view_grapheme,
        .columns = state->columns,
        .rows = state->rows,
        .modes = header->modes,
        .cursor_row = header->cursor_row,
        .cursor_column = header->cursor_column,
        .cursor_style = header->cursor_style,
        .cursor_blink = header->cursor_blink != 0,
    };
    return view;
}

void iso_view_destroy(IsoViewState *state)
{
    free(state->shadow);
    free(state->raw);
    free(state->scratch);
    state->shadow = NULL;
    state->raw = NULL;
    state->scratch = NULL;
    state->has_frame = false;
    state->force_full = false;
}

/* adopt a parser spawned elsewhere (the session broker — required once the
   ui is seccomp-confined and cannot fork). same ownership as self-spawn */
bool iso_client_adopt(IsoClient *client, int control_fd, int shm_fd, pid_t child,
                      uint16_t columns, uint16_t rows)
{
    memset(client, 0, sizeof(*client));
    client->control_fd = control_fd;
    client->shm_fd = shm_fd;
    client->child = child;
    client->owns_child = false; /* broker/handoff parent reaps it */
    client->segment_size = iso_segment_size_for(columns, rows);
    client->base = MAP_FAILED;
    return true;
}

#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
