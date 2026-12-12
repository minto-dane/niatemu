#ifndef NIATEMU_PLATFORM_WORKSPACE_H
#define NIATEMU_PLATFORM_WORKSPACE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WORKSPACE_MAX_TABS 8u
#define WORKSPACE_MAX_PANES 8u
#define WORKSPACE_MAX_NODES 15u
#define WORKSPACE_TITLE_CAPACITY 256u
#define WORKSPACE_CWD_CAPACITY 1024u
#define WORKSPACE_SCROLLBACK_CAPACITY 4096u

typedef struct WorkspaceNodeSnapshot {
    bool active;
    bool vertical;
    int parent;
    int first;
    int second;
    int pane_index;
    uint8_t ratio;
} WorkspaceNodeSnapshot;

typedef struct WorkspaceTabSnapshot {
    bool present;
    unsigned slot;
    char title[WORKSPACE_TITLE_CAPACITY];
    int root;
    int active_node;
    unsigned pane_count;
    WorkspaceNodeSnapshot nodes[WORKSPACE_MAX_NODES];
} WorkspaceTabSnapshot;

typedef struct WorkspacePaneSnapshot {
    bool present;
    unsigned tab_slot;
    unsigned pane_index;
    char working_directory[WORKSPACE_CWD_CAPACITY];
    uint8_t scrollback[WORKSPACE_SCROLLBACK_CAPACITY];
    size_t scrollback_length;
} WorkspacePaneSnapshot;

typedef struct WorkspaceSnapshot {
    WorkspaceTabSnapshot tabs[WORKSPACE_MAX_TABS];
    WorkspacePaneSnapshot panes[WORKSPACE_MAX_PANES];
    unsigned tab_count;
    unsigned pane_total;
    unsigned active_slot;
    /* logical window size at save time; zero when unknown (older snapshots) */
    unsigned window_width;
    unsigned window_height;
} WorkspaceSnapshot;

void workspace_snapshot_init(WorkspaceSnapshot *snapshot);
bool workspace_snapshot_parse(WorkspaceSnapshot *snapshot, const char *bytes, size_t length);
size_t workspace_snapshot_serialize(const WorkspaceSnapshot *snapshot, char *destination, size_t capacity);
bool workspace_snapshot_write_fd(int fd, const WorkspaceSnapshot *snapshot);

#endif
