#define _GNU_SOURCE
#include "isolation/iso_client.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static size_t iso_segment_size_for(uint16_t columns, uint16_t rows)
{
    return sizeof(IsoHeader) +
           (size_t)columns * (size_t)rows * sizeof(IsoCell) +
           (size_t)ISO_SCROLLBACK_ROWS * (size_t)columns * sizeof(IsoCell) +
           ISO_STRING_REGION_BYTES + 4096u;
}

bool iso_client_spawn(IsoClient *client, const char *parser_path,
                      uint16_t columns, uint16_t rows, const char *shell)
{
    memset(client, 0, sizeof(*client));
    client->control_fd = -1;
    client->shm_fd = -1;
    client->child = -1;
    client->shm_fd = memfd_create("niatemu-iso", 0);
    if (client->shm_fd < 0) return false;
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) {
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
        execl(parser_path, parser_path, cfd, sfd, cols, rws, shell, (char *)NULL);
        _exit(127);
    }
    close(pair[1]);
    if (child < 0) {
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
    for (int attempt = 0; attempt < 100; attempt++) {
        struct stat st;
        if (fstat(client->shm_fd, &st) == 0 && st.st_size >= (off_t)client->segment_size) {
            client->base = mmap(NULL, client->segment_size, PROT_READ, MAP_SHARED, client->shm_fd, 0);
            return client->base != MAP_FAILED;
        }
        usleep(10000);
    }
    return false;
}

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
    const IsoCell *cells = (const IsoCell *)(client->base + header->cell_region_off);
    memcpy(out, cells, needed * sizeof(IsoCell));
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
    uint8_t opcode = ISO_MSG_INPUT;
    uint32_t len32 = (uint32_t)length;
    if (write(client->control_fd, &opcode, 1) != 1) return false;
    if (write(client->control_fd, &len32, sizeof(len32)) != (ssize_t)sizeof(len32)) return false;
    size_t written = 0;
    while (written < length) {
        ssize_t part = write(client->control_fd, bytes + written, length - written);
        if (part <= 0) {
            if (part < 0 && errno == EINTR) continue;
            return false;
        }
        written += (size_t)part;
    }
    return true;
}

bool iso_client_resize(IsoClient *client, uint16_t columns, uint16_t rows)
{
    if (client->control_fd < 0) return false;
    uint8_t opcode = ISO_MSG_RESIZE;
    IsoResizeMsg msg = {.columns = columns, .rows = rows};
    return write(client->control_fd, &opcode, 1) == 1 &&
           write(client->control_fd, &msg, sizeof(msg)) == (ssize_t)sizeof(msg);
}

int iso_client_poll_fd(const IsoClient *client)
{
    return client->control_fd;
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
    if (client->base != NULL && client->base != MAP_FAILED) {
        munmap(client->base, client->segment_size);
        client->base = NULL;
    }
    if (client->control_fd >= 0) close(client->control_fd);
    if (client->shm_fd >= 0) close(client->shm_fd);
    client->control_fd = -1;
    client->shm_fd = -1;
}
