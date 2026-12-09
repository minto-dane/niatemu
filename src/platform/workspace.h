#ifndef AEGIS_PLATFORM_WORKSPACE_H
#define AEGIS_PLATFORM_WORKSPACE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WORKSPACE_MAX_TABS 8u
#define WORKSPACE_TITLE_CAPACITY 256u
#define WORKSPACE_CWD_CAPACITY 1024u
#define WORKSPACE_SCROLLBACK_CAPACITY 4096u

typedef struct WorkspaceTabSnapshot {
    bool present;
    unsigned slot;
    char title[WORKSPACE_TITLE_CAPACITY];
    char working_directory[WORKSPACE_CWD_CAPACITY];
    uint8_t scrollback[WORKSPACE_SCROLLBACK_CAPACITY];
    size_t scrollback_length;
} WorkspaceTabSnapshot;

typedef struct WorkspaceSnapshot {
    WorkspaceTabSnapshot tabs[WORKSPACE_MAX_TABS];
    unsigned tab_count;
    unsigned active_slot;
} WorkspaceSnapshot;

void workspace_snapshot_init(WorkspaceSnapshot *snapshot);
bool workspace_snapshot_parse(WorkspaceSnapshot *snapshot, const char *bytes, size_t length);
size_t workspace_snapshot_serialize(const WorkspaceSnapshot *snapshot, char *destination, size_t capacity);
bool workspace_snapshot_write_fd(int fd, const WorkspaceSnapshot *snapshot);

#endif
