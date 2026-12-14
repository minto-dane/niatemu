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
    int status;
    pid_t result = waitpid(client->child, &status, WNOHANG);
    return result == 0;
}

void iso_client_destroy(IsoClient *client)
{
    if (client->control_fd >= 0) close(client->control_fd);
    client->control_fd = -1;
    /* the parser exits on control-channel eof, but do not rely on it: the
       child is both a resource and a security boundary, so teardown is
       explicit. sigterm first (the parser kills its shell on exit), then
       reap — the ui is the parent and an unreaped child is a zombie leak */
    if (client->child > 0) {
        kill(client->child, SIGTERM);
        int status;
        for (int attempt = 0; attempt < 50; attempt++) {
            pid_t reaped = waitpid(client->child, &status, WNOHANG);
            if (reaped == client->child) break;
            if (attempt == 49) {
                kill(client->child, SIGKILL);
                (void)waitpid(client->child, &status, 0);
            }
            struct timespec tiny = {.tv_sec = 0, .tv_nsec = 20000000};
            nanosleep(&tiny, NULL);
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
    if (state->shadow == NULL || state->raw == NULL) {
        free(state->shadow); free(state->raw);
        state->shadow = NULL; state->raw = NULL;
        return false;
    }
    state->client = client;
    state->columns = columns;
    state->rows = rows;
    state->scroll_offset = 0;
    return true;
}

bool iso_view_refresh(IsoViewState *state)
{
    const IsoHeader *header = iso_client_header(state->client);
    if (header == NULL || header->magic != ISO_MAGIC) return false;
    /* counter gate: frame conversion is the dominant cost of any render
       pass and callers arrive once per cell — skip unless the parser
       published. a torn read of the counter is benign: a spurious refresh
       costs one frame copy, a missed one is corrected by the next call */
    uint32_t published = header->frame_counter;
    __sync_synchronize();
    if (state->refreshed_frame == published && state->shadow != NULL) return true;
    size_t needed = (size_t)header->columns * header->rows;
    size_t have = (size_t)state->columns * state->rows;
    if (needed != have) {
        /* resize the shadow to match the parser's geometry — resize protocol
           is capped by the fixed segment size, so this only shrinks/grows
           within bounded cost */
        TermCell *shadow = realloc(state->shadow, needed * sizeof(TermCell));
        IsoCell *raw = realloc(state->raw, needed * sizeof(IsoCell));
        if (shadow == NULL || raw == NULL || needed == 0) return false;
        state->shadow = shadow;
        state->raw = raw;
        state->columns = header->columns;
        state->rows = header->rows;
        have = needed;
    }
    size_t cells = (size_t)header->columns * header->rows;
    if (cells > have) cells = have;
    if (!iso_client_read_frame(state->client, state->raw, cells)) return false;
    for (size_t i = 0; i < cells; i++) {
        TermCell *out = &state->shadow[i];
        const IsoCell *in = &state->raw[i];
        out->scalar = in->scalar;
        out->width = in->width;
        out->continuation = in->continuation != 0;
        out->drawn = in->scalar != 0 || in->grapheme_off != 0u;
        out->attrs = in->attrs;
        out->hyperlink = 0; /* indices are parser-local — hyperlink ui wiring is a protocol extension */
        out->foreground = in->foreground;
        out->background = in->background;
    }
    state->refreshed_frame = published;
    return true;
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
    state->shadow = NULL;
    state->raw = NULL;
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
    client->segment_size = iso_segment_size_for(columns, rows);
    client->base = MAP_FAILED;
    return true;
}

#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
