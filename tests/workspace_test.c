#include "platform/workspace.h"

#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { fprintf(stderr, "CHECK failed %s:%d\n", __FILE__, __LINE__); return 1; } } while (0)

int main(void)
{
    WorkspaceSnapshot snapshot;
    workspace_snapshot_init(&snapshot);
    snapshot.tabs[0].present = true;
    snapshot.tabs[0].slot = 0;
    snprintf(snapshot.tabs[0].title, sizeof(snapshot.tabs[0].title), "editor");
    snprintf(snapshot.tabs[0].working_directory, sizeof(snapshot.tabs[0].working_directory), "/tmp/project one");
    snapshot.tabs[1].present = true;
    snapshot.tabs[1].slot = 1;
    snprintf(snapshot.tabs[1].title, sizeof(snapshot.tabs[1].title), "tests");
    snprintf(snapshot.tabs[1].working_directory, sizeof(snapshot.tabs[1].working_directory), "/tmp");
    static const uint8_t restored_text[] = "line one\nline two";
    memcpy(snapshot.tabs[1].scrollback, restored_text, sizeof(restored_text) - 1u);
    snapshot.tabs[1].scrollback_length = sizeof(restored_text) - 1u;
    snapshot.tab_count = 2;
    snapshot.active_slot = 1;

    char serialized[4096];
    size_t length = workspace_snapshot_serialize(&snapshot, serialized, sizeof(serialized));
    CHECK(length != 0 && length < sizeof(serialized));

    WorkspaceSnapshot parsed;
    CHECK(workspace_snapshot_parse(&parsed, serialized, length));
    CHECK(parsed.tab_count == 2);
    CHECK(parsed.active_slot == 1);
    CHECK(strcmp(parsed.tabs[0].title, "editor") == 0);
    CHECK(strcmp(parsed.tabs[0].working_directory, "/tmp/project one") == 0);
    CHECK(strcmp(parsed.tabs[1].title, "tests") == 0);
    CHECK(parsed.tabs[1].scrollback_length == sizeof(restored_text) - 1u);
    CHECK(memcmp(parsed.tabs[1].scrollback, restored_text, sizeof(restored_text) - 1u) == 0);
    CHECK(!workspace_snapshot_parse(&parsed, "bad\n", 4));
    return 0;
}
