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
    prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
    return niatemu_platform_run(argc, argv);
}
