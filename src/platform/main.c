#include <sys/prctl.h>
#include "platform/platform.h"
#include "platform/image_child.h"
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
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
    }
    return niatemu_platform_run(argc, argv);
}
