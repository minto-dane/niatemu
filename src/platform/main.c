#include <sys/prctl.h>
#include "platform/platform.h"

int main(int argc, char **argv)
{
    prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
    return niatemu_platform_run(argc, argv);
}
