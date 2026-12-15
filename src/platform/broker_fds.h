#ifndef NIATEMU_BROKER_FDS_H
#define NIATEMU_BROKER_FDS_H

#include <fcntl.h>
#include <unistd.h>

/* Brokers run after fork without exec. CLOEXEC alone would leave them
   holding other brokers' pipes and a detached tab's inherited descriptors
   until the whole window exits. Keep only stdio and our own channel. */
static inline int broker_child_channel(int fd)
{
#ifdef __linux__
    if (fd > 3) {
        if (dup3(fd, 3, O_CLOEXEC) < 0) _exit(1);
        fd = 3;
    }
    closefrom(fd == 3 ? 4 : 3);
#endif
    return fd;
}

#endif
