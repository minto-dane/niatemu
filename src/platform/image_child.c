#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "platform/image_child.h"
#include "render/image_decode.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <stddef.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#endif

#define IMAGE_CHILD_MAX_INPUT IMAGE_DECODE_MAX_INPUT
#define IMAGE_CHILD_MAX_DIM IMAGE_DECODE_MAX_DIMENSION
#define IMAGE_CHILD_MAX_PIXELS IMAGE_DECODE_MAX_PIXELS

static bool write_all_fd(int fd, const void *data, size_t length)
{
    const uint8_t *bytes = data;
    while (length != 0) {
        ssize_t written = write(fd, bytes, length);
        if (written < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        bytes += (size_t)written;
        length -= (size_t)written;
    }
    return true;
}

static bool read_all_fd(int fd, void *data, size_t length)
{
    uint8_t *bytes = data;
    while (length != 0) {
        ssize_t got = read(fd, bytes, length);
        if (got < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (got == 0) return false;
        bytes += (size_t)got;
        length -= (size_t)got;
    }
    return true;
}

#if defined(__linux__)
/* the strictest useful filter: memory management for the allocator, fd io on
   the pipes, signals/exit — no open, no exec, no sockets, no ptrace. the
   decoder only needs malloc + pipe io */
#define CHILD_ALLOW(number) \
    BPF_JUMP(BPF_JMP + BPF_JEQ + BPF_K, (unsigned)(number), 0, 1), \
    BPF_STMT(BPF_RET + BPF_K, SECCOMP_RET_ALLOW)
static void child_install_strict_filter(void)
{
    struct sock_filter filter[] = {
        BPF_STMT(BPF_LD + BPF_W + BPF_ABS, (unsigned)offsetof(struct seccomp_data, arch)),
        BPF_JUMP(BPF_JMP + BPF_JEQ + BPF_K, AUDIT_ARCH_X86_64, 1, 0),
        BPF_STMT(BPF_RET + BPF_K, SECCOMP_RET_KILL_PROCESS),
        BPF_STMT(BPF_LD + BPF_W + BPF_ABS, (unsigned)offsetof(struct seccomp_data, nr)),
#ifdef SYS_read
        CHILD_ALLOW(SYS_read),
#endif
#ifdef SYS_write
        CHILD_ALLOW(SYS_write),
#endif
#ifdef SYS_close
        CHILD_ALLOW(SYS_close),
#endif
#ifdef SYS_brk
        CHILD_ALLOW(SYS_brk),
#endif
#ifdef SYS_mmap
        CHILD_ALLOW(SYS_mmap),
#endif
#ifdef SYS_munmap
        CHILD_ALLOW(SYS_munmap),
#endif
#ifdef SYS_mremap
        CHILD_ALLOW(SYS_mremap),
#endif
#ifdef SYS_mprotect
        CHILD_ALLOW(SYS_mprotect),
#endif
#ifdef SYS_exit
        CHILD_ALLOW(SYS_exit),
#endif
#ifdef SYS_exit_group
        CHILD_ALLOW(SYS_exit_group),
#endif
#ifdef SYS_rt_sigreturn
        CHILD_ALLOW(SYS_rt_sigreturn),
#endif
#ifdef SYS_rt_sigprocmask
        CHILD_ALLOW(SYS_rt_sigprocmask),
#endif
#ifdef SYS_fstat
        CHILD_ALLOW(SYS_fstat),
#endif
#ifdef SYS_getpid
        CHILD_ALLOW(SYS_getpid),
#endif
#ifdef SYS_futex
        CHILD_ALLOW(SYS_futex),
#endif
#ifdef SYS_madvise
        CHILD_ALLOW(SYS_madvise),
#endif
#ifdef SYS_getrandom
        CHILD_ALLOW(SYS_getrandom),
#endif
#ifdef SYS_sigaltstack
        CHILD_ALLOW(SYS_sigaltstack),
#endif
        BPF_STMT(BPF_RET + BPF_K, SECCOMP_RET_KILL_PROCESS),
    };
    struct sock_fprog program = {
        .len = (unsigned short)(sizeof(filter) / sizeof(filter[0])),
        .filter = filter,
    };
    (void)prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
    (void)prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program);
}
#else
static void child_install_strict_filter(void) { }
#endif

/* protocol: parent writes [u32le length][png bytes]; child answers
   [u32le width][u32le height] followed by width*height*4 rgba bytes, or
   zero width/height on failure */
static void decoder_child_main(int input_fd, int output_fd)
{
    child_install_strict_filter();
    for (;;) {
        uint32_t length = 0;
        uint8_t header[4];
        if (!read_all_fd(input_fd, header, sizeof(header))) _exit(0);
        length = (uint32_t)header[0] | ((uint32_t)header[1] << 8u) |
                 ((uint32_t)header[2] << 16u) | ((uint32_t)header[3] << 24u);
        if (length == 0 || length > IMAGE_CHILD_MAX_INPUT) {
            uint32_t zero[2] = {0, 0};
            if (!write_all_fd(output_fd, zero, sizeof(zero))) _exit(1);
            /* resynchronisation is impossible — length unknown means bytes
               remain in the pipe; the only safe move is to die */
            _exit(1);
        }
        uint8_t *png = malloc(length);
        if (png == NULL) _exit(1);
        if (!read_all_fd(input_fd, png, length)) _exit(0);
        int width = 0;
        int height = 0;
        uint8_t *rgba = image_decode_rgba(png, length, &width, &height);
        free(png);
        uint32_t reply[2];
        if (rgba == NULL || width <= 0 || height <= 0 || width > IMAGE_CHILD_MAX_DIM ||
            height > IMAGE_CHILD_MAX_DIM || (size_t)width * (size_t)height > IMAGE_CHILD_MAX_PIXELS) {
            reply[0] = 0;
            reply[1] = 0;
            free(rgba);
            if (!write_all_fd(output_fd, reply, sizeof(reply))) _exit(1);
            continue;
        }
        reply[0] = (uint32_t)width;
        reply[1] = (uint32_t)height;
        size_t bytes = (size_t)width * (size_t)height * 4u;
        if (!write_all_fd(output_fd, reply, sizeof(reply)) ||
            !write_all_fd(output_fd, rgba, bytes)) _exit(1);
        free(rgba);
    }
}


/* helper-process entry: runs the decoder loop on the inherited pipe fds.
   never returns */
void image_decoder_helper_main(int input_fd, int output_fd)
{
    decoder_child_main(input_fd, output_fd);
    _exit(0);
}

bool image_decoder_start(ImageDecoderChild *child)
{
    if (child == NULL) return false;
    memset(child, 0, sizeof(*child));
    child->to_child[0] = child->to_child[1] = -1;
    child->from_child[0] = child->from_child[1] = -1;
#if defined(__linux__)
    if (pipe2(child->to_child, O_CLOEXEC) != 0) return false;
    if (pipe2(child->from_child, O_CLOEXEC) != 0) {
#else
    if (pipe(child->to_child) != 0) return false;
    if (pipe(child->from_child) != 0) {
#endif
        close(child->to_child[0]);
        close(child->to_child[1]);
        return false;
    }
    pid_t parent_pid = getpid();
    pid_t pid = fork();
    if (pid < 0) {
        close(child->to_child[0]);
        close(child->to_child[1]);
        close(child->from_child[0]);
        close(child->from_child[1]);
        return false;
    }
    if (pid == 0) {
        /* ignored dispositions survive exec — if this ui was itself
           spawned by the session broker it may carry SIG_IGN for SIGCHLD;
           the helper must start from defaults like any fresh program */
        (void)signal(SIGCHLD, SIG_DFL);
        /* last-resort lifetime bound: this helper belongs to exactly one ui
           process and never migrates, so it must not outlive it even when a
           forked sibling inherited the pipe ends and EOF never arrives */
        (void)prctl(PR_SET_PDEATHSIG, SIGTERM, 0, 0, 0);
        if (getppid() != parent_pid) _exit(1);
        /* the parent's pipe ends must not survive into the helper, or the
           helper itself keeps the pipe open and EOF never reaches it when
           the parent dies — the helper would leak forever */
        close(child->to_child[1]);
        close(child->from_child[0]);
        fcntl(child->to_child[0], F_SETFD, 0L);
        fcntl(child->from_child[1], F_SETFD, 0L);
        /* re-exec the binary in helper mode: fork-in-threaded-process is
           undefined for anything but exec, so the decoder never runs on
           inherited thread state */
        char in_arg[16];
        char out_arg[16];
        snprintf(in_arg, sizeof(in_arg), "%d", child->to_child[0]);
        snprintf(out_arg, sizeof(out_arg), "%d", child->from_child[1]);
        execl("/proc/self/exe", "niatemu", "--image-decoder-helper", in_arg, out_arg, (char *)NULL);
        _exit(1);
    }
    close(child->to_child[0]);
    close(child->from_child[1]);
    child->to_child[0] = child->from_child[1] = -1;
    child->pid = pid;
    child->active = true;
    return true;
}

uint8_t *image_decoder_decode(ImageDecoderChild *child, const uint8_t *png, size_t length,
                              int *width, int *height)
{
    if (child == NULL || !child->active || png == NULL || length == 0 ||
        length > IMAGE_CHILD_MAX_INPUT || width == NULL || height == NULL) {
        return NULL;
    }
    uint8_t header[4] = {
        (uint8_t)(length & 0xffu),
        (uint8_t)((length >> 8u) & 0xffu),
        (uint8_t)((length >> 16u) & 0xffu),
        (uint8_t)((length >> 24u) & 0xffu),
    };
    if (!write_all_fd(child->to_child[1], header, sizeof(header)) ||
        !write_all_fd(child->to_child[1], png, length)) {
        child->active = false;
        return NULL;
    }
    uint32_t reply[2];
    if (!read_all_fd(child->from_child[0], reply, sizeof(reply)) || reply[0] == 0 || reply[1] == 0 ||
        reply[0] > IMAGE_CHILD_MAX_DIM || reply[1] > IMAGE_CHILD_MAX_DIM ||
        (size_t)reply[0] * (size_t)reply[1] > IMAGE_CHILD_MAX_PIXELS) {
        if (reply[0] != 0 || reply[1] != 0) child->active = false;
        return NULL;
    }
    size_t bytes = (size_t)reply[0] * (size_t)reply[1] * 4u;
    if (bytes == 0 || bytes > (size_t)IMAGE_CHILD_MAX_PIXELS * 4u) {
        child->active = false;
        return NULL;
    }
    uint8_t *rgba = malloc(bytes);
    if (rgba == NULL) return NULL;
    if (!read_all_fd(child->from_child[0], rgba, bytes)) {
        free(rgba);
        child->active = false;
        return NULL;
    }
    *width = (int)reply[0];
    *height = (int)reply[1];
    return rgba;
}

void image_decoder_stop(ImageDecoderChild *child)
{
    if (child == NULL) return;
    if (child->to_child[1] >= 0) close(child->to_child[1]);
    if (child->from_child[0] >= 0) close(child->from_child[0]);
    child->to_child[1] = child->from_child[0] = -1;
    child->active = false;
    /* closing the request pipe is the helper's EOF exit path, but the
       helper is this process's child: without waitpid it stays behind
       as a defunct entry for the rest of the window's lifetime (one per
       window — the helper is started exactly once per ui process).
       reap with escalation; ECHILD means already reaped/auto-reaped */
    if (child->pid > 0) {
        pid_t pid = child->pid;
        int status = 0;
        bool reaped = false;
        for (int attempt = 0; attempt < 20 && !reaped; attempt++) {
            pid_t result = waitpid(pid, &status, WNOHANG);
            if (result == pid || (result < 0 && errno == ECHILD)) reaped = true;
            else if (result < 0 && errno != EINTR) reaped = true;
            else {
                struct timespec delay = {.tv_sec = 0, .tv_nsec = 10000000L};
                (void)nanosleep(&delay, NULL);
            }
        }
        if (!reaped) (void)kill(pid, SIGTERM);
        for (int attempt = 0; attempt < 20 && !reaped; attempt++) {
            pid_t result = waitpid(pid, &status, WNOHANG);
            if (result == pid || (result < 0 && errno == ECHILD)) reaped = true;
            else if (result < 0 && errno != EINTR) reaped = true;
            else {
                struct timespec delay = {.tv_sec = 0, .tv_nsec = 10000000L};
                (void)nanosleep(&delay, NULL);
            }
        }
        if (!reaped) {
            (void)kill(pid, SIGKILL);
            for (;;) {
                pid_t result = waitpid(pid, &status, 0);
                if (result == pid || (result < 0 && errno != EINTR)) break;
            }
        }
        child->pid = -1;
    }
}
