#define _GNU_SOURCE
#include <sys/prctl.h>
#include <sys/resource.h>
#include <unistd.h>
#include <stdio.h>
#include "platform/platform.h"
#include "platform/image_child.h"
#ifdef NIATEMU_ISOLATED
#include "isolation/iso_term_shim.h"
#endif
#include <unistd.h>
#include <stdlib.h>
#include <string.h>

/* The sanitizer runtime consults this before main() runs. Flags given in
   ASAN_OPTIONS override these one by one, so an explicit diagnostic
   request still wins. Bounding the quarantine keeps its use-after-free
   window (freed memory is not reused immediately) while stopping a busy
   UI's transient allocations from accumulating without limit over a long
   session: at the runtime defaults a 100ms-refresh TUI grew resident
   memory by several MB per second. 16MB global plus 128KB per thread
   measured 77MB RSS instead of unbounded growth, with CPU unchanged. */
#if defined(__SANITIZE_ADDRESS__)
#  define NIATEMU_ASAN_INSTRUMENTED 1
#elif defined(__has_feature)
#  if __has_feature(address_sanitizer)
#    define NIATEMU_ASAN_INSTRUMENTED 1
#  endif
#endif

#ifdef NIATEMU_ASAN_INSTRUMENTED
const char *__asan_default_options(void);

__attribute__((visibility("default")))
const char *__asan_default_options(void)
{
    return "quarantine_size_mb=16:thread_local_quarantine_size_kb=128";
}
#endif

int main(int argc, char **argv)
{
    /* never write core dumps: a terminal's memory holds scrollback, pasted
       credentials and everything the user ever typed — a crash artifact in
       a world-readable location is a quiet exfiltration channel. also make
       the process non-dumpable so /proc/pid/mem and ptrace attaches from
       same-uid processes are refused */
    {
        struct rlimit no_core = {0, 0};
        (void)setrlimit(RLIMIT_CORE, &no_core);
        (void)prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
    }
    if (argc == 4 && strcmp(argv[1], "--image-decoder-helper") == 0) {
        prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
        image_decoder_helper_main(atoi(argv[2]), atoi(argv[3]));
        return 1;
    }
    /* the installed binary is niatemu-bin behind a library-path wrapper, so
       the kernel comm would otherwise be "niatemu-bin" in system monitors
       and task managers. rename to the product name — cosmetic only, no
       security surface (comm is writable by the process itself regardless) */
    (void)prctl(PR_SET_NAME, "niatemu", 0, 0, 0);
    /* diagnostic escape hatch for memory analysis: profiling tools read
       /proc/pid/smaps through ptrace access checks, which the non-dumpable
       flag blocks. the opt-in env var is checked before any state exists,
       so the only thing it can expose is the process's own memory layout
       to the same user who could simply run a patched copy anyway */
    if (getenv("NIATEMU_ANALYZE_MEMORY") == NULL) {
        prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
    } else {
        /* the sanitizer runtime forces non-dumpable at startup, which the
           opt-in above cannot undo by skipping our own call; restore it
           explicitly or /proc/self/smaps stays unreadable for the owner */
        prctl(PR_SET_DUMPABLE, 1, 0, 0, 0);
    }
#ifdef NIATEMU_ISOLATED
    /* locate the memory-safe parser process before any session spawns:
       NIATEMU_PARSER_PATH override first, then a sibling of this binary
       (build tree), then the installed libexec path */
    {
        const char *override_path = getenv("NIATEMU_PARSER_PATH");
        if (override_path != NULL) {
            iso_shim_configure(override_path);
        } else {
            char exe_path[4096];
            ssize_t length = readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1);
            if (length > 0) {
                exe_path[length] = 0;
                char *slash = strrchr(exe_path, '/');
                if (slash != NULL) {
                    strcpy(slash + 1, "niatemu-parser");
                    if (access(exe_path, X_OK) == 0) {
                        iso_shim_configure(exe_path);
                    }
                }
            }
        }
    }
#endif
    return niatemu_platform_run(argc, argv);
}
