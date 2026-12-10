#ifndef NIATEMU_PLATFORM_FONT_BROKER_H
#define NIATEMU_PLATFORM_FONT_BROKER_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

typedef struct FontBroker {
    int socket;
    pid_t child;
} FontBroker;

typedef struct FontBrokerMemory {
    void *mapping;
    size_t length;
} FontBrokerMemory;

void font_broker_init(FontBroker *broker);
bool font_broker_start(FontBroker *broker);
bool font_broker_load(FontBroker *broker, const char *path, FontBrokerMemory *memory);
void font_broker_memory_release(FontBrokerMemory *memory);
void font_broker_stop(FontBroker *broker);

#endif
