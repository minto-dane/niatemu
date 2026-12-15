#define _POSIX_C_SOURCE 200809L
#include "platform/app_scope.h"

#if defined(__linux__)
#include <dbus/dbus.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#else
#include <stdlib.h>
#endif

static bool span_contains(const char *start, const char *end, const char *needle)
{
    size_t needle_length = strlen(needle);
    if (needle_length == 0) return true;
    for (const char *position = start; position + needle_length <= end; position++) {
        if (memcmp(position, needle, needle_length) == 0) return true;
    }
    return false;
}

bool app_scope_cgroup_is_grouped(const char *cgroup_text)
{
    if (cgroup_text == NULL) return false;
    const char *line = cgroup_text;
    while (*line != '\0') {
        const char *end = strchr(line, '\n');
        size_t length = end != NULL ? (size_t)(end - line) : strlen(line);
        /* cgroup v2 is "0::/path"; v1 is "id:controllers:/path". The path
           always follows the final colon on the line. */
        const char *last_colon = NULL;
        for (size_t i = 0; i < length; i++) {
            if (line[i] == ':') last_colon = line + i;
        }
        if (last_colon != NULL) {
            const char *path = last_colon + 1;
            const char *path_end = line + length;
            const char *slice = NULL;
            for (const char *position = path; position + 11u <= path_end; position++) {
                if (memcmp(position, "/app.slice/", 11u) == 0) {
                    slice = position;
                    break;
                }
            }
            if (slice != NULL) {
                const char *component = slice + 11u;
                const char *component_end = component;
                while (component_end < path_end && *component_end != '/') component_end++;
                bool app_unit = (component_end - component >= 4u && memcmp(component, "app-", 4u) == 0) ||
                                (component_end - component >= 5u && memcmp(component, "apps-", 5u) == 0) ||
                                (component_end - component >= 8u && memcmp(component, "flatpak-", 8u) == 0) ||
                                (component_end - component >= 5u && memcmp(component, "dbus-", 5u) == 0);
                if (app_unit && span_contains(component, component_end, "niatemu")) return true;
            }
        }
        if (end == NULL) break;
        line = end + 1;
    }
    return false;
}

#if defined(__linux__)
static bool current_cgroup_is_grouped(void)
{
    int fd = open("/proc/self/cgroup", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buffer[4096];
    ssize_t length = read(fd, buffer, sizeof(buffer) - 1u);
    (void)close(fd);
    if (length <= 0) return false;
    buffer[length] = '\0';
    return app_scope_cgroup_is_grouped(buffer);
}

static bool current_cgroup_has_scope(const char *scope)
{
    int fd = open("/proc/self/cgroup", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buffer[4096];
    ssize_t length = read(fd, buffer, sizeof(buffer) - 1u);
    (void)close(fd);
    if (length <= 0) return false;
    buffer[length] = '\0';
    const char *end = buffer + (size_t)length;
    return span_contains(buffer, end, scope);
}

/* StartTransientUnit returns a job: wait briefly for its start job to attach
   this PID so children forked next inherit the new cgroup. */
static bool wait_for_scope(const char *scope)
{
    for (unsigned attempt = 0; attempt < 250u; attempt++) {
        if (current_cgroup_has_scope(scope)) return true;
        struct timespec delay = {.tv_sec = 0, .tv_nsec = 2000000L};
        (void)nanosleep(&delay, NULL);
    }
    return current_cgroup_has_scope(scope);
}

static DBusConnection *open_user_bus(DBusError *error)
{
    char runtime_address[512];
    const char *address = getenv("DBUS_SESSION_BUS_ADDRESS");
    if (address == NULL || address[0] == '\0') {
        const char *runtime = getenv("XDG_RUNTIME_DIR");
        if (runtime == NULL || runtime[0] == '\0') return NULL;
        int written = snprintf(runtime_address, sizeof(runtime_address), "unix:path=%s/bus", runtime);
        if (written <= 0 || (size_t)written >= sizeof(runtime_address)) return NULL;
        address = runtime_address;
    } else if (strncmp(address, "autolaunch:", 11) == 0) {
        /* Never start a bus daemon merely to ask about an app scope. */
        return NULL;
    }
    DBusConnection *connection = dbus_connection_open_private(address, error);
    if (connection == NULL) return NULL;
    /* A private connection must never make the terminal exit when the
       session bus goes away. */
    dbus_connection_set_exit_on_disconnect(connection, FALSE);
    if (!dbus_bus_register(connection, error)) {
        dbus_connection_close(connection);
        dbus_connection_unref(connection);
        return NULL;
    }
    return connection;
}

static bool append_string_property(DBusMessageIter *properties, const char *name, const char *value)
{
    DBusMessageIter entry;
    DBusMessageIter variant;
    if (!dbus_message_iter_open_container(properties, DBUS_TYPE_STRUCT, NULL, &entry)) return false;
    if (!dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &name)) return false;
    if (!dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &variant)) return false;
    if (!dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &value)) return false;
    if (!dbus_message_iter_close_container(&entry, &variant)) return false;
    return dbus_message_iter_close_container(properties, &entry);
}

static bool append_pids_property(DBusMessageIter *properties, dbus_uint32_t pid)
{
    DBusMessageIter entry;
    DBusMessageIter variant;
    DBusMessageIter pids;
    const char *name = "PIDs";
    if (!dbus_message_iter_open_container(properties, DBUS_TYPE_STRUCT, NULL, &entry)) return false;
    if (!dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &name)) return false;
    if (!dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "au", &variant)) return false;
    if (!dbus_message_iter_open_container(&variant, DBUS_TYPE_ARRAY, "u", &pids)) return false;
    if (!dbus_message_iter_append_basic(&pids, DBUS_TYPE_UINT32, &pid)) return false;
    if (!dbus_message_iter_close_container(&variant, &pids)) return false;
    if (!dbus_message_iter_close_container(&entry, &variant)) return false;
    return dbus_message_iter_close_container(properties, &entry);
}
#endif

bool app_scope_register(void)
{
#if defined(__linux__)
    if (getenv("NIATEMU_DISABLE_APP_SCOPE") != NULL) return false;
    if (current_cgroup_is_grouped()) return true;

    DBusError error;
    dbus_error_init(&error);
    DBusConnection *connection = open_user_bus(&error);
    if (connection == NULL) {
        dbus_error_free(&error);
        return false;
    }
    bool registered = false;
    DBusMessage *message = dbus_message_new_method_call(
        "org.freedesktop.systemd1", "/org/freedesktop/systemd1",
        "org.freedesktop.systemd1.Manager", "StartTransientUnit");
    char unit[64];
    int unit_length = snprintf(unit, sizeof(unit), "app-niatemu-%ld.scope", (long)getpid());
    if (message != NULL && unit_length > 0 && (size_t)unit_length < sizeof(unit)) {
        DBusMessageIter arguments;
        DBusMessageIter properties;
        DBusMessageIter aux;
        dbus_message_set_auto_start(message, FALSE);
        dbus_message_iter_init_append(message, &arguments);
        const char *unit_name = unit;
        const char *mode = "fail";
        bool ok = dbus_message_iter_append_basic(&arguments, DBUS_TYPE_STRING, &unit_name);
        if (ok) ok = dbus_message_iter_append_basic(&arguments, DBUS_TYPE_STRING, &mode);
        if (ok) ok = dbus_message_iter_open_container(&arguments, DBUS_TYPE_ARRAY, "(sv)", &properties);
        if (ok) ok = append_pids_property(&properties, (dbus_uint32_t)getpid());
        if (ok) ok = append_string_property(&properties, "Slice", "app.slice");
        if (ok) ok = append_string_property(&properties, "Description", "niatemu terminal");
        if (ok) ok = append_string_property(&properties, "CollectMode", "inactive-or-failed");
        if (ok) ok = dbus_message_iter_close_container(&arguments, &properties);
        if (ok) ok = dbus_message_iter_open_container(&arguments, DBUS_TYPE_ARRAY, "(sa(sv))", &aux);
        if (ok) ok = dbus_message_iter_close_container(&arguments, &aux);
        if (ok) {
            DBusMessage *reply = dbus_connection_send_with_reply_and_block(connection, message, 1000, &error);
            if (reply != NULL) {
                registered = wait_for_scope(unit);
                dbus_message_unref(reply);
            }
        }
    }
    if (message != NULL) dbus_message_unref(message);
    dbus_connection_close(connection);
    dbus_connection_unref(connection);
    dbus_error_free(&error);
    return registered;
#else
    return false;
#endif
}
