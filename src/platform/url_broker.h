#ifndef NIATEMU_PLATFORM_URL_BROKER_H
#define NIATEMU_PLATFORM_URL_BROKER_H

#include <stdbool.h>
#include <sys/types.h>

#define URL_BROKER_MAX_URI 255u

typedef struct UrlBroker {
    int request_fd;
    pid_t child;
} UrlBroker;

void url_broker_init(UrlBroker *broker);
bool url_broker_start(UrlBroker *broker);
bool url_broker_open(UrlBroker *broker, const char *uri);
void url_broker_stop(UrlBroker *broker);

#endif
