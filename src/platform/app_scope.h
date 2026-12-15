#ifndef NIATEMU_PLATFORM_APP_SCOPE_H
#define NIATEMU_PLATFORM_APP_SCOPE_H

#include <stdbool.h>

/* Put this process in a dedicated systemd user application scope before any
   helpers or PTY children are forked. Returns true when the process is
   already in a niatemu app scope or was moved into one. Never required for
   startup: absent systemd/D-Bus environments simply return false. */
bool app_scope_register(void);

/* Exposed for unit tests; touches no process state. */
bool app_scope_cgroup_is_grouped(const char *cgroup_text);

#endif
