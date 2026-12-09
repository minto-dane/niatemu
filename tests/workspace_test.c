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
    snapshot.tabs[0].root = 0;
    snapshot.tabs[0].active_node = 2;
    snapshot.tabs[0].pane_count = 2;
    snapshot.tabs[0].nodes[0] = (WorkspaceNodeSnapshot){
        .active = true, .vertical = true, .parent = -1, .first = 1, .second = 2, .pane_index = -1, .ratio = 60,
    };
    snapshot.tabs[0].nodes[1] = (WorkspaceNodeSnapshot){
        .active = true, .vertical = false, .parent = 0, .first = -1, .second = -1, .pane_index = 0, .ratio = 50,
    };
    snapshot.tabs[0].nodes[2] = (WorkspaceNodeSnapshot){
        .active = true, .vertical = false, .parent = 0, .first = -1, .second = -1, .pane_index = 1, .ratio = 50,
    };
    snapshot.panes[0].present = true;
    snapshot.panes[0].tab_slot = 0;
    snapshot.panes[0].pane_index = 0;
    snprintf(snapshot.panes[0].working_directory, sizeof(snapshot.panes[0].working_directory), "/tmp/project one");
    snapshot.panes[1].present = true;
    snapshot.panes[1].tab_slot = 0;
    snapshot.panes[1].pane_index = 1;
    snprintf(snapshot.panes[1].working_directory, sizeof(snapshot.panes[1].working_directory), "/tmp");
    static const uint8_t restored_text[] = "line one\nline two";
    memcpy(snapshot.panes[1].scrollback, restored_text, sizeof(restored_text) - 1u);
    snapshot.panes[1].scrollback_length = sizeof(restored_text) - 1u;
    snapshot.tab_count = 1;
    snapshot.pane_total = 2;
    snapshot.active_slot = 0;

    char serialized[8192];
    size_t length = workspace_snapshot_serialize(&snapshot, serialized, sizeof(serialized));
    CHECK(length != 0 && length < sizeof(serialized));

    WorkspaceSnapshot parsed;
    CHECK(workspace_snapshot_parse(&parsed, serialized, length));
    CHECK(parsed.tab_count == 1);
    CHECK(parsed.pane_total == 2);
    CHECK(parsed.active_slot == 0);
    CHECK(strcmp(parsed.tabs[0].title, "editor") == 0);
    CHECK(parsed.tabs[0].root == 0 && parsed.tabs[0].active_node == 2 && parsed.tabs[0].pane_count == 2);
    CHECK(parsed.tabs[0].nodes[0].active && parsed.tabs[0].nodes[0].vertical);
    CHECK(parsed.tabs[0].nodes[0].first == 1 && parsed.tabs[0].nodes[0].second == 2);
    CHECK(parsed.tabs[0].nodes[0].pane_index == -1 && parsed.tabs[0].nodes[0].ratio == 60);
    CHECK(parsed.tabs[0].nodes[1].pane_index == 0 && parsed.tabs[0].nodes[2].pane_index == 1);
    CHECK(parsed.panes[0].present && parsed.panes[0].pane_index == 0);
    CHECK(strcmp(parsed.panes[0].working_directory, "/tmp/project one") == 0);
    CHECK(parsed.panes[1].scrollback_length == sizeof(restored_text) - 1u);
    CHECK(memcmp(parsed.panes[1].scrollback, restored_text, sizeof(restored_text) - 1u) == 0);
    CHECK(!workspace_snapshot_parse(&parsed, "bad\n", 4));
    return 0;
}
