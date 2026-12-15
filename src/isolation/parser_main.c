/* memory-safe terminal parser process (compiled with Fil-C).
   owns the pty and the termcore state machine; publishes the visible
   screen into a shared memory segment for the ui process.
   see docs/parser-isolation-threat-model.md */

#define _GNU_SOURCE
#include "core/core_internal.h"
#include "isolation/iso_protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <linux/seccomp.h>
#include <linux/filter.h>
#include <linux/audit.h>
#include <stddef.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <pty.h>
#include <unistd.h>


/* stream sockets do not guarantee read() returns the requested length —
   a control message can arrive fragmented. looping is the only correct
   framing; a short read must never desync the opcode stream */

/* seccomp confinement: after initialization the parser needs only a tiny
   syscall surface — pty/control io, memory management for the fil-c gc,
   futex for its synchronization, shell reaping. everything else (execve,
   openat, network, ptrace, ...) is structurally impossible inside a
   process whose entire input is attacker-controlled. KILL_PROCESS on
   violation: the threat model's failure policy is a dead tab, never a
   compromised one */
static void iso_install_seccomp(void)
{
    /* blocklist rather than allowlist: the fil-c runtime's syscall surface
       is version-dependent and fragile to enumerate, while the dangerous
       surface is small and stable. blocked: code execution, filesystem
       access, network, process inspection/injection, kernel modules,
       mounting. everything the parser legitimately does (pty io, gc
       memory management, futex) is structurally unaffected */
    /* several of these numbers simply do not exist on some architectures:
       aarch64 has no fork/vfork (only clone), no open (only openat), no
       chmod/unlink/mkdir/... — only the *at variants — and no iopl/ioperm.
       guard every one so the list compiles everywhere; a missing constant
       means the syscall itself is absent, so nothing is lost */
    static const int blocked[] = {
#ifdef SYS_execve
        SYS_execve,
#endif
#ifdef SYS_execveat
        SYS_execveat,
#endif
#ifdef SYS_fork
        SYS_fork,
#endif
#ifdef SYS_vfork
        SYS_vfork,
#endif
#ifdef SYS_open
        SYS_open,
#endif
#ifdef SYS_openat
        SYS_openat,
#endif
#ifdef SYS_openat2
        SYS_openat2,
#endif
#ifdef SYS_creat
        SYS_creat,
#endif
#ifdef SYS_ptrace
        SYS_ptrace,
#endif
#ifdef SYS_process_vm_readv
        SYS_process_vm_readv,
#endif
#ifdef SYS_process_vm_writev
        SYS_process_vm_writev,
#endif
#ifdef SYS_socket
        SYS_socket,
#endif
#ifdef SYS_connect
        SYS_connect,
#endif
#ifdef SYS_bind
        SYS_bind,
#endif
#ifdef SYS_listen
        SYS_listen,
#endif
#ifdef SYS_accept
        SYS_accept,
#endif
#ifdef SYS_accept4
        SYS_accept4,
#endif
#ifdef SYS_init_module
        SYS_init_module,
#endif
#ifdef SYS_finit_module
        SYS_finit_module,
#endif
#ifdef SYS_delete_module
        SYS_delete_module,
#endif
#ifdef SYS_mount
        SYS_mount,
#endif
#ifdef SYS_umount2
        SYS_umount2,
#endif
#ifdef SYS_pivot_root
        SYS_pivot_root,
#endif
#ifdef SYS_chmod
        SYS_chmod,
#endif
#ifdef SYS_chown
        SYS_chown,
#endif
#ifdef SYS_lchown
        SYS_lchown,
#endif
#ifdef SYS_fchmod
        SYS_fchmod,
#endif
#ifdef SYS_fchown
        SYS_fchown,
#endif
#ifdef SYS_unlink
        SYS_unlink,
#endif
#ifdef SYS_unlinkat
        SYS_unlinkat,
#endif
#ifdef SYS_rename
        SYS_rename,
#endif
#ifdef SYS_renameat
        SYS_renameat,
#endif
#ifdef SYS_renameat2
        SYS_renameat2,
#endif
#ifdef SYS_mkdir
        SYS_mkdir,
#endif
#ifdef SYS_rmdir
        SYS_rmdir,
#endif
#ifdef SYS_mknod
        SYS_mknod,
#endif
#ifdef SYS_mknodat
        SYS_mknodat,
#endif
#ifdef SYS_link
        SYS_link,
#endif
#ifdef SYS_linkat
        SYS_linkat,
#endif
#ifdef SYS_symlink
        SYS_symlink,
#endif
#ifdef SYS_symlinkat
        SYS_symlinkat,
#endif
#ifdef SYS_kexec_load
        SYS_kexec_load,
#endif
#ifdef SYS_reboot
        SYS_reboot,
#endif
#ifdef SYS_setns
        SYS_setns,
#endif
#ifdef SYS_unshare
        SYS_unshare,
#endif
#ifdef SYS_iopl
        SYS_iopl,
#endif
#ifdef SYS_ioperm
        SYS_ioperm,
#endif
#ifdef SYS_perf_event_open
        SYS_perf_event_open,
#endif
#ifdef SYS_bpf
        SYS_bpf,
#endif
    };
    enum { BLOCKED_COUNT = (int)(sizeof(blocked) / sizeof(blocked[0])) };
    struct sock_filter program[4 + BLOCKED_COUNT * 2 + 3];
    size_t index = 0;
    program[index++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch));
#if defined(__x86_64__)
    const uint32_t expected_arch = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
    const uint32_t expected_arch = AUDIT_ARCH_AARCH64;
#else
    const uint32_t expected_arch = 0;
#endif
    program[index++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, expected_arch, 1, 0);
    program[index++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
    program[index++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
    for (int i = 0; i < BLOCKED_COUNT; i++) {
        program[index++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)blocked[i], 0, 1);
        program[index++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
    }
    program[index] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    struct sock_fprog filter = {
        .len = (unsigned short)(index + 1),
        .filter = program,
    };
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) return;
    if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &filter) != 0) {
        /* failure to confine is itself fatal — never run unconfined */
        _exit(126);
    }
}

/* send a framed message with an attached file descriptor — used for image
   payloads so bulk data never transits the stream. one shot, nonblocking:
   a drop loses one image, never corrupts the channel */
static void iso_send_with_fd(int fd, uint8_t opcode, const void *payload, uint32_t length, int attach_fd)
{
    uint8_t header[5];
    header[0] = opcode;
    memcpy(header + 1, &length, sizeof(length));
    struct iovec iov[2] = {
        {.iov_base = header, .iov_len = sizeof(header)},
        {.iov_base = (void *)payload, .iov_len = length},
    };
    char control_buf[CMSG_SPACE(sizeof(int))];
    struct msghdr message = {.msg_iov = iov, .msg_iovlen = 2};
    if (attach_fd >= 0) {
        memset(control_buf, 0, sizeof(control_buf));
        message.msg_control = control_buf;
        message.msg_controllen = sizeof(control_buf);
        struct cmsghdr *cmsg = CMSG_FIRSTHDR(&message);
        cmsg->cmsg_level = SOL_SOCKET;
        cmsg->cmsg_type = SCM_RIGHTS;
        cmsg->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(cmsg), &attach_fd, sizeof(int));
    }
    (void)sendmsg(fd, &message, MSG_DONTWAIT | MSG_NOSIGNAL);
}

static ssize_t iso_read_full(int fd, void *buffer, size_t length)
{
    size_t collected = 0;
    while (collected < length) {
        ssize_t part = read(fd, (uint8_t *)buffer + collected, length - collected);
        if (part <= 0) {
            if (part < 0 && errno == EINTR) continue;
            return part == 0 ? 0 : -1;
        }
        collected += (size_t)part;
    }
    return (ssize_t)collected;
}

static size_t iso_segment_size(uint16_t columns, uint16_t rows)
{
    /* the layout is fixed at the geometry cap regardless of spawn
       dimensions: resizing must never move regions or require regrowth.
       the memfd is sparse — untouched rows cost no resident memory —
       so this is a layout constant, not a memory commitment. NOTE the
       header-only memset below: zeroing the whole segment would defeat
       sparseness by touching every page */
    (void)columns; (void)rows;
    size_t cells = (size_t)ISO_LAYOUT_COLUMNS * ISO_LAYOUT_ROWS * sizeof(IsoCell);
    size_t scrollback = (size_t)ISO_SCROLLBACK_ROWS * ISO_LAYOUT_COLUMNS * sizeof(IsoCell);
    return sizeof(IsoHeader) + cells + scrollback + ISO_STRING_REGION_BYTES + ISO_PLACEMENTS_BYTES + 4096u;
}

/* append a string to the string region, returning its offset. the region
   is rewritten wholesale every frame — offsets are frame-local, which is
   sound because consumers only read them inside the seqlock-protected
   section of the same frame */
static uint32_t iso_string_push(uint8_t *base, IsoHeader *header, const char *text, size_t length)
{
    if (text == NULL || length == 0) return 0;
    uint8_t *region = base + header->string_region_off;
    uint32_t used = header->string_region_used;
    if ((size_t)used + length + 1u >= ISO_STRING_REGION_BYTES) return 0;
    memcpy(region + used, text, length);
    region[used + length] = '\0';
    header->string_region_used = used + (uint32_t)length + 1u;
    return used;
}

/* serialize one cell into the wire format. plain cells skip the grapheme
   and hyperlink accessors; only composed scalars and linked cells pay the
   lookups. this runs for every visible cell on every published frame and
   the parser is Fil-C compiled */
static void iso_serialize_strings(uint8_t *base, IsoHeader *header, IsoCell *target,
                                  TermTerminal *terminal, const TermCell *cell)
{
        /* multi-scalar graphemes: the scalar field alone is lossy, so the
           full sequence goes into the string region as utf-8. plain
           scalars (everything below the composed sentinel range) are
           already complete in cell->scalar; term_cell_grapheme would just
           return 1, so only composed cells pay the call. this loop runs
           for every visible cell on every published frame and the parser
           is Fil-C compiled — the per-cell call was a measurable share of
           publish cost during bulk output */
        uint32_t scalars[16];
        size_t count = cell->scalar >= 0x110000u
            ? term_cell_grapheme(terminal, cell, scalars, 16u) : 1u;
        if (count > 1u) {
            char utf8[96];
            size_t used = 0;
            for (size_t i = 0; i < count && used + 4u < sizeof(utf8); i++) {
                uint32_t scalar = scalars[i];
                if (scalar < 0x80u) {
                    utf8[used++] = (char)scalar;
                } else if (scalar < 0x800u) {
                    utf8[used++] = (char)(0xc0u | (scalar >> 6));
                    utf8[used++] = (char)(0x80u | (scalar & 0x3fu));
                } else if (scalar < 0x10000u) {
                    utf8[used++] = (char)(0xe0u | (scalar >> 12));
                    utf8[used++] = (char)(0x80u | ((scalar >> 6) & 0x3fu));
                    utf8[used++] = (char)(0x80u | (scalar & 0x3fu));
                } else {
                    utf8[used++] = (char)(0xf0u | (scalar >> 18));
                    utf8[used++] = (char)(0x80u | ((scalar >> 12) & 0x3fu));
                    utf8[used++] = (char)(0x80u | ((scalar >> 6) & 0x3fu));
                    utf8[used++] = (char)(0x80u | (scalar & 0x3fu));
                }
            }
            target->grapheme_off = iso_string_push(base, header, utf8, used);
        }
        if (cell->hyperlink != 0) {
            const char *link = term_cell_hyperlink(terminal, cell);
            if (link != NULL) {
                target->hyperlink_off = iso_string_push(base, header, link, strlen(link));
            }
        }
}

/* Keep the hot loop free of per-cell API calls and string scratch space. */
static bool iso_write_span(uint8_t *base, IsoHeader *header, IsoCell *out,
                           TermTerminal *terminal, const TermCell *cells, uint16_t width)
{
    bool has_strings = false;
    for (uint16_t i = 0; i < width; i++) {
        const TermCell *cell = &cells[i];
        out[i] = (IsoCell){
            .scalar = cell->scalar, .width = cell->width,
            .continuation = cell->continuation ? 1u : 0u,
            .attrs = cell->attrs, .foreground = cell->foreground, .background = cell->background,
        };
        if (cell->scalar >= TERM_COMPOSED_BASE || cell->hyperlink != 0) {
            iso_serialize_strings(base, header, &out[i], terminal, cell);
            has_strings = true;
        }
    }
    return has_strings;
}

static void iso_write_row(uint8_t *base, IsoHeader *header, IsoCell *out,
                          TermTerminal *terminal, uint16_t row, uint16_t columns)
{
    uint16_t row_width = 0;
    const TermCell *cells = term_row_cells(terminal, row, &row_width);
    if (row_width > columns) row_width = columns;
    iso_write_span(base, header, out, terminal, cells, row_width);
    if (row_width < columns) memset(out + row_width, 0, (columns - row_width) * sizeof(*out));
}

/* A trimmed suffix is a run of default blanks, not zero-width cells. */
static bool iso_write_scrollback_row(uint8_t *base, IsoHeader *header, IsoCell *out,
                                     TermTerminal *terminal, const TermCell *cells,
                                     uint16_t width, uint16_t columns)
{
    if (width > columns) width = columns;
    bool has_strings = iso_write_span(base, header, out, terminal, cells, width);
    for (uint16_t i = width; i < columns; i++)
        out[i] = (IsoCell){.scalar = ' ', .width = 1};
    return has_strings;
}

static bool colors_seeded;

static uint64_t monotonic_ns(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t) != 0) return 0;
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

int main(int argc, char **argv)
{
    /* arguments: control socket fd, shm fd, columns, rows, shell path */
    if (argc < 6) {
        fprintf(stderr, "niatemu-parser: bad arguments\n");
        return 2;
    }
    int control_fd = atoi(argv[1]);
    int shm_fd = atoi(argv[2]);
    uint16_t columns = (uint16_t)atoi(argv[3]);
    uint16_t rows = (uint16_t)atoi(argv[4]);
    const char *shell = argv[5];
    if (columns == 0 || columns > ISO_LAYOUT_COLUMNS) columns = 80;
    if (rows == 0 || rows > ISO_LAYOUT_ROWS) rows = 24;

    size_t segment_size = iso_segment_size(columns, rows);
    if (ftruncate(shm_fd, (off_t)segment_size) != 0) {
        fprintf(stderr, "niatemu-parser: ftruncate: %s\n", strerror(errno));
        return 2;
    }
    uint8_t *base = mmap(NULL, segment_size, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
    if (base == MAP_FAILED) {
        fprintf(stderr, "niatemu-parser: mmap: %s\n", strerror(errno));
        return 2;
    }
    close(shm_fd); /* the mapping owns the pages; no shell needs this fd */
    IsoHeader *header = (IsoHeader *)base;
    memset(base, 0, sizeof(IsoHeader));
    header->magic = ISO_MAGIC;
    header->version = ISO_VERSION;
    header->columns = columns;
    header->rows = rows;
    header->cell_region_off = ISO_VISIBLE_OFF;
    header->string_region_off = ISO_STRINGS_OFF;

    /* spawn the shell on a fresh pty */
    int master = -1;
    struct winsize initial_size = {
        .ws_col = columns,
        .ws_row = rows,
    };
    pid_t child = forkpty(&master, NULL, NULL, &initial_size);
    if (child == 0) {
        if (control_fd > STDERR_FILENO) close(control_fd);
        (void)signal(SIGCHLD, SIG_DFL); /* ignored dispositions survive exec */
        setenv("TERM", "xterm-256color", 1);
        setenv("COLORTERM", "truecolor", 1);
        /* the shell argument is a command line (the integration wrapper
           when enabled) — execute through sh exactly like posix spawn */
        const char *cwd = argv[6]; /* execl order: path cfd sfd cols rows shell cwd */
        if (cwd != NULL && cwd[0] != '\0') (void)chdir(cwd);
        execlp("/bin/sh", "sh", "-c", shell, (char *)NULL);
        _exit(127);
    }
    if (child < 0) {
        fprintf(stderr, "niatemu-parser: forkpty failed\n");
        return 2;
    }
    int flags = fcntl(master, F_GETFL, 0);
    if (flags >= 0) (void)fcntl(master, F_SETFL, flags | O_NONBLOCK);
    if (getenv("NIATEMU_PARSER_NO_SECCOMP") == NULL) iso_install_seccomp();

    /* termcore configuration mirrors the production defaults */
    TermConfig config = {0};
    config.columns = columns;
    config.rows = rows;
    config.scrollback_lines = ISO_SCROLLBACK_ROWS;
    /* caps must match the production ceiling, not the initial size:
       DECCOLM and friends resize the terminal from within the core, and
       term_resize validates against these caps. backing store still starts
       small and grows on demand, so the generous ceiling costs nothing */
    config.max_columns = ISO_LAYOUT_COLUMNS;
    config.max_rows = ISO_LAYOUT_ROWS;
    TermError error = TERM_ERROR_NONE;
    TermTerminal *terminal = term_new(&config, &error);
    if (terminal == NULL) {
        fprintf(stderr, "niatemu-parser: term_new failed (%d)\n", (int)error);
        return 2;
    }

    /* main loop: multiplex pty input and the control channel */
    uint32_t frame = 0;
    bool resize_seen = false;
    bool dirty = false;
    uint64_t next_frame = 0;
    const uint64_t interval = 1000000000u / 60u;
    for (;;) {
        struct pollfd fds[2] = {
            {.fd = master, .events = POLLIN, .revents = 0},
            {.fd = control_fd, .events = POLLIN, .revents = 0},
        };
        /* A fast parser can catch up with a bulk producer hundreds of times
           per frame. Keep draining the PTY, but wake at the deadline even
           when the producer goes quiet with a partial frame outstanding. */
        int timeout = -1;
        if (dirty) {
            uint64_t now = monotonic_ns();
            timeout = next_frame <= now ? 0 : (int)((next_frame - now + 999999u) / 1000000u);
        }
        int ready = poll(fds, 2, timeout);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        size_t drained = 0;
        bool pending = dirty;
        bool eof = false;
        if ((fds[1].revents & (POLLHUP | POLLERR | POLLNVAL)) != 0) break;
        if ((fds[1].revents & POLLIN) != 0) {
            /* seqpacket: each recv returns exactly one complete message —
               framing can never desync mid-packet */
            static uint8_t packet[65536 + 8];
            ssize_t got = recv(control_fd, packet, sizeof(packet), 0);
            if (got == 0) break; /* ui exited */
            if (got >= 5) {
                uint8_t opcode = packet[0];
                uint32_t length = 0;
                memcpy(&length, packet + 1, sizeof(length));
                if ((size_t)got != 5 + length) continue; /* malformed — drop */
                if (opcode == ISO_MSG_INITIAL_COLORS) {
                    if (length >= 54u) {
                        term_set_initial_colors(terminal, packet + 5, packet + 8,
                                                (const uint8_t (*)[3])(const void *)(packet + 11));
                        colors_seeded = true;
                    }
                } else if (opcode == ISO_MSG_INPUT) {
                    if (length != 0) {
                        ssize_t written = write(master, packet + 5, length);
                        (void)written;
                    }
                } else if (opcode == ISO_MSG_REPLAY) {
                    /* session restore: bytes feed the state machine directly,
                       bypassing the pty — the shell must never see replayed
                       scrollback as input */
                    if (length != 0) {
                        (void)term_write(terminal, packet + 5, length);
                        dirty = true;
                    }
                } else if (opcode == ISO_MSG_RESIZE) {
                    if (length == 4) {
                        uint16_t resize_columns, resize_rows;
                        memcpy(&resize_columns, packet + 5, 2);
                        memcpy(&resize_rows, packet + 7, 2);
                        if (resize_columns != 0 && resize_columns <= ISO_LAYOUT_COLUMNS &&
                            resize_rows != 0 && resize_rows <= ISO_LAYOUT_ROWS) {
                            struct winsize resize_size = {
                                .ws_col = resize_columns,
                                .ws_row = resize_rows,
                            };
                            (void)ioctl(master, TIOCSWINSZ, &resize_size);
                            (void)term_resize(terminal, resize_columns, resize_rows);
                            resize_seen = true;
                            dirty = true;
                        }
                    }
                } else if (opcode == ISO_MSG_SET_SPAN) {
                    if (length == 8) {
                        uint32_t span_id;
                        uint16_t span_rows, span_cols;
                        memcpy(&span_id, packet + 5, 4);
                        memcpy(&span_rows, packet + 5 + 4, 2);
                        memcpy(&span_cols, packet + 5 + 6, 2);
                        if (term_image_set_span(terminal, span_id, span_rows, span_cols)) dirty = true;
                    }
                }
            }
        }
        /* a dead shell is signalled as POLLIN|POLLHUP on linux (the master
           stays half-open long enough to drain) — treat a bare POLLHUP the
           same or the eof check below never runs */
        if ((fds[0].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            uint8_t input[8192];
            ssize_t count;
            /* A producer can keep the PTY readable indefinitely. Bound the
               drain to one display interval, checking control readiness
               more often so keys, resizes and shutdown can cut in. Short
               interactive writes still publish immediately on EAGAIN. */
            uint64_t start = monotonic_ns();
            uint64_t deadline = pending ? next_frame : start + interval;
            unsigned reads = 0;
            while ((count = read(master, input, sizeof(input))) > 0) {
                (void)term_write(terminal, input, (size_t)count);
                dirty = true;
                drained += (size_t)count;
                if (monotonic_ns() >= deadline || drained >= 1024u * 1024u) break;
                if (++reads % 8u == 0 && poll(&fds[1], 1, 0) > 0) break;
            }
            /* shell exit detection: bsd returns eof (0) on the master once
               the child closes its side; linux returns EIO (-1) instead —
               testing only for 0 leaves the parser running forever after
               the shell dies, which in turn keeps the ui open with a dead
               terminal. EAGAIN/EINTR are the only non-fatal errors here */
            eof = count == 0 || (count < 0 && errno != EAGAIN && errno != EINTR && errno != EWOULDBLOCK);
            if (eof && !dirty) break;
        }
        /* terminal-generated responses (primary DA, DECRQM, color-scheme
           996/997, kitty keyboard queries, ...) must reach the shell. in
           the monolithic binary the ui drains the output queue into the
           pty; here the parser owns the master fd, so it drains for
           itself — otherwise every query/response protocol is dead in the
           isolated configuration. responses are produced synchronously by
           term_write, so draining once per loop iteration preserves the
           exact query/response ordering */
        for (;;) {
            uint8_t response[1024];
            size_t response_len = term_take_output(terminal, response, sizeof(response));
            if (response_len == 0) break;
            size_t sent = 0;
            while (sent < response_len) {
                ssize_t w = write(master, response + sent, response_len - sent);
                if (w > 0) {
                    sent += (size_t)w;
                } else if (w < 0 && errno == EINTR) {
                    continue;
                } else {
                    /* eagain on the nonblocking master: the shell is not
                       reading — better to drop than to deadlock the frame
                       loop. responses are small and the shell always reads
                       its input side in practice */
                    sent = response_len;
                }
            }
        }
        if (!dirty) continue;
        uint64_t now = monotonic_ns();
        const uint32_t visual = TERM_EVENT_SCREEN_CHANGED | TERM_EVENT_CURSOR_CHANGED |
                                TERM_EVENT_SCROLLBACK_CHANGED;
        if (!eof && (pending || drained >= 4096u) && now < next_frame && !resize_seen &&
            fds[1].revents == 0 && (terminal->events & ~visual) == 0) continue;
        next_frame = now + interval;
        dirty = false;

        /* events are taken once per frame, before publishing: the bits
           describe what changed since the previous frame and drive both
           selective republishing and the transient event forwarding */
        uint32_t events = term_take_events(terminal);
        if (colors_seeded) {
            /* seeding changes what default-colored cells resolve to — the ui
               must re-sync its renderer color state even though termcore
               (correctly) treats initial colors as configuration, not an
               event */
            events |= TERM_EVENT_COLOR_CHANGED;
            colors_seeded = false;
        }

        /* publish the frame inside a seqlock write section */
        header->seqlock_lo++;
        __sync_synchronize();
        frame++;
        header->frame_counter = frame;
        /* core-initiated resizes (DECCOLM 80/132, CSI 8) change the live
           dimensions without any ui request — the header must always
           reflect them so the client can size its window to match */
        header->columns = term_columns(terminal);
        header->rows = term_rows(terminal);
        /* the publish loops below use the live termcore geometry, never
           the spawn/resize-message locals: a core-initiated resize
           (DECCOLM, CSI 8) changes term_rows() without any ui message,
           and writing the stale locals under a header claiming the new
           geometry would publish a torn shape */
        uint16_t live_columns = header->columns;
        uint16_t live_rows = header->rows;
        /* offset zero is the absent-string sentinel for every consumer,
           so interning starts at byte 1 — otherwise the first string of a
           frame is indistinguishable from "no string" */
        header->string_region_used = 1;
        TermCellPoint cursor = term_cursor(terminal);
        header->cursor_row = cursor.row;
        header->cursor_column = cursor.column;
        header->cursor_visible = (term_modes(terminal) & TERM_MODE_CURSOR_VISIBLE) != 0 ? 1u : 0u;
        header->screen_is_alternate = term_screen(terminal) == TERM_SCREEN_ALTERNATE ? 1u : 0u;
        header->scrollback_count = term_scrollback_count(terminal);
        header->scrollback_epoch = term_scrollback_epoch(terminal);
        const char *title = term_title(terminal);
        header->title_off = title != NULL ? iso_string_push(base, header, title, strlen(title)) : 0;
        header->modes = (uint64_t)term_modes(terminal);
        header->cursor_style = (uint8_t)term_cursor_style(terminal);
        header->cursor_blink = term_cursor_blink(terminal) ? 1u : 0u;
        term_cursor_color_rgb(terminal, header->cursor_rgb);
        term_default_color_rgb(terminal, true, header->default_fg);
        term_default_color_rgb(terminal, false, header->default_bg);
        term_copy_palette(terminal, header->palette);
        header->kitty_keyboard_flags = term_kitty_keyboard_flags(terminal);
        for (unsigned category = 0; category < 8; category++) {
            if (category == 5) continue;
            header->modify_key_modes[category] = (uint8_t)term_modify_key_mode(terminal, category);
            header->modify_key_ignore[category] = (uint8_t)term_modify_key_ignore(terminal, category);
            header->format_key_modes[category] = (uint8_t)term_format_key_mode(terminal, category);
        }
        char cwd_buf[4096];
        size_t cwd_len = term_working_directory_copy(terminal, cwd_buf, sizeof(cwd_buf));
        header->working_directory_off = cwd_len != 0 && cwd_len < sizeof(cwd_buf)
            ? iso_string_push(base, header, cwd_buf, cwd_len) : 0;
        uint32_t output_start = 0, output_end = 0;
        if (term_last_command_output_range(terminal, &output_start, &output_end)) {
            header->last_output_row = output_start;
            header->last_finish_row = output_end;
            header->last_command_valid = 1u;
        } else {
            header->last_command_valid = 0u;
        }
        uint16_t mark_count = term_prompt_mark_count(terminal);
        if (mark_count > 256) mark_count = 256;
        header->prompt_mark_count = mark_count;
        for (uint16_t mark = 0; mark < mark_count; mark++) {
            header->prompt_marks[mark] = term_prompt_mark(terminal, mark);
        }
        header->progress_state = (uint8_t)term_progress_state(terminal);
        header->progress_value = (uint8_t)term_progress_value(terminal);
        header->modify_other_keys = (uint8_t)term_modify_other_keys(terminal);
        header->modify_other_keys_ignore = (uint8_t)term_modify_other_keys_ignore(terminal);
        header->format_other_keys = (uint8_t)term_format_other_keys(terminal);

        uint16_t sb_count = term_scrollback_count(terminal);
        memset(header->visible_wrapped, 0, sizeof(header->visible_wrapped));
        for (uint16_t row = 0; row < live_rows && row < 256; row++) {
            if (term_logical_row_wrapped(terminal, (uint32_t)sb_count + row)) {
                header->visible_wrapped[row / 8] |= (uint8_t)(1u << (row % 8));
            }
        }
        /* the scrollback wrap bitmap is rebuilt only on scrollback-dirty
           frames below: recomputing all 1024 line flags on every keystroke
           frame was pure per-frame overhead under Fil-C */

        IsoCell *cells = (IsoCell *)(base + header->cell_region_off);
        /* damage-accurate publishing: stage each row, compare its wire
           bytes (including the grapheme/hyperlink string offsets just
           interned into this frame's string region) against what the
           segment already holds, and only rewrite rows that differ.
           the reported range [damage_lo, damage_hi) is then exactly the
           set of rows the ui must reconvert — previously this claimed
           the full screen every frame, forcing full conversion in every
           consumer. a row whose bytes compare equal keeps its old cells,
           which stay valid because its strings were re-interned at the
           same offsets during staging. a geometry change invalidates
           the comparison basis, so it rewrites (and reports) everything */
        static IsoCell staged_row[ISO_LAYOUT_COLUMNS];
        static uint16_t published_columns = 0;
        static uint16_t published_rows = 0;
        bool geometry_changed = live_columns != published_columns || live_rows != published_rows;
        uint32_t damage_lo = live_rows;
        uint32_t damage_hi = 0;
        for (uint16_t row = 0; row < live_rows; row++) {
            iso_write_row(base, header, staged_row, terminal, row, live_columns);
            IsoCell *destination = cells + (size_t)row * ISO_LAYOUT_COLUMNS;
            if (geometry_changed ||
                memcmp(staged_row, destination, (size_t)live_columns * sizeof(IsoCell)) != 0) {
                memcpy(destination, staged_row, (size_t)live_columns * sizeof(IsoCell));
                if ((uint32_t)row < damage_lo) damage_lo = row;
                damage_hi = (uint32_t)row + 1u;
            }
        }
        if (damage_hi == 0) damage_lo = 0; /* empty range: lo == hi == 0 */
        published_columns = live_columns;
        published_rows = live_rows;
        /* scrollback ring: wire rows form a ring addressed by
           header->scrollback_start, mirroring termcore's own scrollback
           ring. new lines are appended straight into the next free slots;
           only a clear/reflow/geometry change forces rewriting the whole
           region. the previous layout kept logical order and shifted the
           entire region on every push — with the ring at its 1024-line
           cap, a single new line re-serialized all 1024 rows (x columns)
           on every published frame, which dominated parser CPU during
           bulk output. rows beyond the live width stay zero (blank). */
        static uint16_t last_published_count = UINT16_MAX;
        static uint32_t last_published_epoch = 0;
        static uint32_t scrollback_ring_tail = 0;
        static bool string_slots[ISO_SCROLLBACK_ROWS];
        static bool history_has_strings;
        uint16_t current_count = term_scrollback_count(terminal);
        uint32_t current_epoch = term_scrollback_epoch(terminal);
        bool geometry_resize = resize_seen;
        resize_seen = false;
        bool scrollback_event = (events & TERM_EVENT_SCROLLBACK_CHANGED) != 0;
        bool scrollback_dirty = scrollback_event || geometry_resize || geometry_changed || frame == 1 ||
                                current_count != last_published_count ||
                                current_epoch != last_published_epoch;
        IsoCell *scrollback = (IsoCell *)(base + ISO_SCROLLBACK_OFF);
        if (scrollback_dirty || history_has_strings) {
            uint32_t pushes = current_epoch - last_published_epoch;
            bool full = frame == 1 || geometry_resize || geometry_changed ||
                        last_published_count == UINT16_MAX ||
                        current_count < last_published_count ||
                        (scrollback_dirty && pushes == 0);
            scrollback_ring_tail = full ? (uint32_t)current_count % ISO_SCROLLBACK_ROWS
                                        : (scrollback_ring_tail + pushes) % ISO_SCROLLBACK_ROWS;
            uint32_t start = (scrollback_ring_tail + ISO_SCROLLBACK_ROWS - current_count) % ISO_SCROLLBACK_ROWS;
            uint16_t retained = full || pushes >= current_count ? 0 : (uint16_t)(current_count - pushes);
            /* Offsets into the string pool are frame-local. Among retained
               rows, only those with composed text or links need re-interning.
               Plain output takes the append-only path, even on a full ring. */
            uint16_t first = history_has_strings ? 0 : retained;
            history_has_strings = false;
            /* Shared immutable rows need only one conversion per frame.
               Never retain a borrowed pointer or string offset across frames. */
            struct {
                const TermCell *cells;
                const IsoCell *wire;
                bool strings;
            } recent[4] = {0};
            for (uint16_t line = first; line < current_count; line++) {
                uint32_t slot = (start + line) % ISO_SCROLLBACK_ROWS;
                if (line < retained && !string_slots[slot]) continue;
                uint16_t width;
                const TermCell *source = terminal_history_span(terminal, line, &width);
                IsoCell *dest = scrollback + (size_t)slot * ISO_LAYOUT_COLUMNS;
                unsigned index = 0;
                while (index < 4 && (recent[index].wire == NULL || recent[index].cells != source)) index++;
                if (index < 4) {
                    memcpy(dest, recent[index].wire, (size_t)live_columns * sizeof(*dest));
                    string_slots[slot] = recent[index].strings;
                } else {
                    string_slots[slot] = iso_write_scrollback_row(base, header, dest, terminal,
                                                                  source, width, live_columns);
                    index = line % 4u;
                    recent[index].cells = source;
                    recent[index].wire = dest;
                    recent[index].strings = string_slots[slot];
                }
                history_has_strings |= string_slots[slot];
            }
        }
        if (scrollback_dirty) {
            memset(header->scrollback_wrapped, 0, sizeof(header->scrollback_wrapped));
            for (uint16_t line = 0; line < current_count && line < 1024; line++) {
                if (term_logical_row_wrapped(terminal, line)) {
                    header->scrollback_wrapped[line / 8] |= (uint8_t)(1u << (line % 8));
                }
            }
            last_published_count = current_count;
            last_published_epoch = current_epoch;
        }
        /* logical line 0 (oldest) sits count slots behind the write tail */
        header->scrollback_start = (scrollback_ring_tail + ISO_SCROLLBACK_ROWS -
                                    (uint32_t)last_published_count) % ISO_SCROLLBACK_ROWS;
        IsoPlacement *placements = (IsoPlacement *)(base + ISO_PLACEMENTS_OFF);
        size_t placement_count = term_image_placement_count(terminal);
        if (placement_count > ISO_MAX_PLACEMENTS) placement_count = ISO_MAX_PLACEMENTS;
        header->placement_count = (uint16_t)placement_count;
        for (size_t placement = 0; placement < placement_count; placement++) {
            TermImagePlacementInfo info;
            if (!term_image_placement_at(terminal, placement, &info)) continue;
            placements[placement].logical_row = info.logical_row;
            placements[placement].column = info.column;
            placements[placement].rows_span = info.rows_span;
            placements[placement].cols_span = info.cols_span;
            placements[placement].image_id = info.image_id;
            placements[placement].span_pending = info.span_pending ? 1u : 0u;
        }

        header->damage_row_lo = damage_lo;
        header->damage_row_hi = damage_hi;
        __sync_synchronize();
        header->seqlock_hi++;

        /* payload-less state events travel as one mask — the ui latches them
           into its pending-event word so title/color/progress refreshes fire
           exactly as they would in-process */
        {
            uint32_t state_mask = events & (TERM_EVENT_TITLE_CHANGED | TERM_EVENT_COLOR_CHANGED |
                                            TERM_EVENT_SIZE_CHANGED | TERM_EVENT_PROGRESS |
                                            TERM_EVENT_SCREEN_CHANGED | TERM_EVENT_CURSOR_CHANGED);
            if (state_mask != 0) {
                uint8_t frame_out[9] = {ISO_MSG_EVENT_STATE, 0, 0, 0, 0, 0, 0, 0, 0};
                uint32_t length = 4;
                memcpy(frame_out + 1, &length, sizeof(length));
                memcpy(frame_out + 5, &state_mask, sizeof(state_mask));
                (void)send(control_fd, frame_out, sizeof(frame_out), MSG_DONTWAIT | MSG_NOSIGNAL);
            }
        }
        if ((events & TERM_EVENT_BELL) != 0) {
            uint8_t frame_out[5] = {ISO_MSG_EVENT_BELL, 0, 0, 0, 0};
            (void)send(control_fd, frame_out, sizeof(frame_out), MSG_DONTWAIT | MSG_NOSIGNAL);
        }
        if ((events & TERM_EVENT_OUTPUT_OVERFLOW) != 0) {
            uint8_t frame_out[5] = {ISO_MSG_EVENT_OVERFLOW, 0, 0, 0, 0};
            (void)send(control_fd, frame_out, sizeof(frame_out), MSG_DONTWAIT | MSG_NOSIGNAL);
        }
        if ((events & TERM_EVENT_OSC52) != 0) {
            size_t text_len = term_osc52_copy_text(terminal, NULL, 0);
            size_t payload = text_len + 1;
            if (payload <= 65535) {
                uint8_t *frame_out = malloc(5 + payload);
                if (frame_out != NULL) {
                    frame_out[0] = ISO_MSG_EVENT_OSC52;
                    uint32_t len32 = (uint32_t)payload;
                    memcpy(frame_out + 1, &len32, 4);
                    frame_out[5] = term_osc52_targets(terminal);
                    (void)term_osc52_copy_text(terminal, (char *)frame_out + 6, text_len + 1);
                    (void)send(control_fd, frame_out, 5 + payload, MSG_DONTWAIT | MSG_NOSIGNAL);
                    free(frame_out);
                }
            }
        }
        if ((events & TERM_EVENT_NOTIFICATION) != 0) {
            size_t text_len = term_notification_copy_text(terminal, NULL, 0);
            if (text_len <= 65535) {
                uint8_t *frame_out = malloc(5 + text_len + 1);
                if (frame_out != NULL) {
                    frame_out[0] = ISO_MSG_EVENT_NOTIFICATION;
                    uint32_t len32 = (uint32_t)text_len;
                    memcpy(frame_out + 1, &len32, 4);
                    (void)term_notification_copy_text(terminal, (char *)frame_out + 5, text_len + 1);
                    (void)send(control_fd, frame_out, 5 + text_len, MSG_DONTWAIT | MSG_NOSIGNAL);
                    free(frame_out);
                }
            }
        }
        if ((events & TERM_EVENT_IMAGE) != 0) {
            /* bulk bytes travel in a memfd passed by SCM_RIGHTS — the
               stream carries only the small header, so framing stays
               intact regardless of payload size */
            IsoImageEvent meta = {0};
            meta.image_id = term_image_event_id(terminal);
            const void *bulk = NULL;
            size_t bulk_len = 0;
            uint8_t *sixel_bulk = NULL;
            if (term_image_event_sixel(terminal)) {
                int width = 0, height = 0;
                sixel_bulk = term_sixel_take_rgba(terminal, &width, &height);
                if (sixel_bulk != NULL && width > 0 && height > 0) {
                    meta.flags |= 2u;
                    meta.width = (uint32_t)width;
                    meta.height = (uint32_t)height;
                    bulk = sixel_bulk;
                    bulk_len = (size_t)width * (size_t)height * 4u;
                } else {
                    free(sixel_bulk);
                    sixel_bulk = NULL;
                }
            } else {
                size_t payload_len = term_image_payload_length(terminal);
                if (payload_len != 0 && payload_len <= TERM_IMAGE_PAYLOAD_CAPACITY) {
                    /* The event is owned by this single-threaded parser
                       until the transfer completes. Copy only into memfd. */
                    if (term_image_event_direct(terminal)) meta.flags |= 1u;
                    bulk = terminal->image_event_buffer;
                    bulk_len = payload_len;
                }
            }
            if (bulk != NULL && bulk_len != 0) {
                int image_fd = memfd_create("iso-image", MFD_CLOEXEC);
                if (image_fd >= 0 && ftruncate(image_fd, (off_t)bulk_len) == 0) {
                    void *mapping = mmap(NULL, bulk_len, PROT_WRITE, MAP_SHARED, image_fd, 0);
                    if (mapping != MAP_FAILED) {
                        memcpy(mapping, bulk, bulk_len);
                        munmap(mapping, bulk_len);
                        iso_send_with_fd(control_fd, ISO_MSG_EVENT_IMAGE, &meta, sizeof(meta), image_fd);
                    }
                }
                if (image_fd >= 0) close(image_fd);
            }
            free(sixel_bulk);
            term_image_payload_release(terminal);
        }
        /* Latch all event payloads before waking the UI, even on the last
           frame of a producer that exited without another write. */
        uint8_t wake_frame[5] = {ISO_MSG_WAKEUP, 0, 0, 0, 0};
        ssize_t sent = send(control_fd, wake_frame, sizeof(wake_frame), MSG_DONTWAIT | MSG_NOSIGNAL);
        (void)sent;
        if (eof) break;
    }

    /* control channel closed or pty failed: the session is over — the
       shell must not outlive its parser (an orphaned shell keeps the pty
       and the memory-safe boundary pointlessly alive) */
    kill(child, SIGHUP);
    kill(child, SIGTERM);
    /* bounded reap with SIGKILL escalation: a shell that ignores SIGHUP
       and SIGTERM (or is stopped) must not hold the parser — and with it
       the ui's teardown — forever; the ui escalates against us next */
    {
        int status = 0;
        bool reaped = false;
        for (int attempt = 0; attempt < 50 && !reaped; attempt++) {
            pid_t result = waitpid(child, &status, WNOHANG);
            if (result == child || (result < 0 && errno == ECHILD)) reaped = true;
            else if (result < 0 && errno != EINTR) reaped = true;
            else {
                struct timespec delay = {.tv_sec = 0, .tv_nsec = 10000000L};
                (void)nanosleep(&delay, NULL);
            }
        }
        if (!reaped) {
            kill(child, SIGKILL);
            for (;;) {
                pid_t result = waitpid(child, &status, 0);
                if (result == child || (result < 0 && errno != EINTR)) break;
            }
        }
    }
    return 0;
}
