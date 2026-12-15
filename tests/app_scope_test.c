#define _POSIX_C_SOURCE 200809L
#include "platform/app_scope.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(1); \
    } \
} while (0)

int main(void)
{
    CHECK(app_scope_cgroup_is_grouped("0::/user.slice/user-1000.slice/user@1000.service/app.slice/app-gnome-niatemu-123.scope\n"));
    CHECK(app_scope_cgroup_is_grouped("0::/user.slice/user-1000.slice/user@1000.service/app.slice/app-niatemu-123.scope/tab.scope\n"));
    CHECK(app_scope_cgroup_is_grouped("1:name=systemd:/user.slice/user@1000.service/app.slice/app-niatemu-123.scope\n"));
    CHECK(!app_scope_cgroup_is_grouped("0::/user.slice/user-1000.slice/user@1000.service/app.slice/app-org.gnome.Terminal-123.scope\n"));
    CHECK(!app_scope_cgroup_is_grouped("0::/user.slice/user-1000.slice/session-4.scope\n"));
    CHECK(!app_scope_cgroup_is_grouped("0::/\n"));
    CHECK(!app_scope_cgroup_is_grouped("0::/user.slice/app.slice/niatemu-other.scope\n"));
    CHECK(!app_scope_cgroup_is_grouped("0::/user.slice/app.slice/app-foo.scope\nniatemu\n"));
    CHECK(!app_scope_cgroup_is_grouped(NULL));
    CHECK(!app_scope_cgroup_is_grouped(""));

    (void)setenv("NIATEMU_DISABLE_APP_SCOPE", "1", 1);
    CHECK(!app_scope_register());
    (void)unsetenv("NIATEMU_DISABLE_APP_SCOPE");
    puts("app scope tests passed");
    return 0;
}
