#ifndef ISO_TERM_SHIM_H
#define ISO_TERM_SHIM_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

/* configuration for the link-time isolated build — see iso_term_shim.c */

/* set the parser executable path used by shim term_new spawns. call once
   at startup before the first session is created */
void iso_shim_set_broker(void *broker);
void iso_shim_set_shell_command(const char *command);
void iso_shim_set_next_command(const char *command, const char *working_directory);
void iso_shim_configure(const char *parser_path);

/* cross-window parser handoff wire format: the detach/merge state blob for
   isolated builds starts with this fixed-size header; anything after it is
   reserved (the terminal state itself never travels — it lives in the shm
   memfd, which is passed alongside the control socket) */
#define ISO_HANDOFF_MAGIC "NISOHND1"
typedef struct IsoHandoffHeader {
    char magic[8];
    int32_t child_pid;
    uint16_t columns;
    uint16_t rows;
    uint8_t reserved[28];
} IsoHandoffHeader;

/* Borrowed input bridge fd for PosixPty.master in isolated builds. */
int iso_shim_input_fd(void *terminal);
/* UI thread only: recycle at most one cleared view between tab changes. */
bool iso_shim_recycle_view(void *terminal);
void iso_shim_drop_view(void);
bool iso_shim_child_alive(void *terminal);
/* parser pid — the child-death token in isolated builds */
pid_t iso_shim_child_pid(void *terminal);
/* pollable fd: readable when the parser published a frame or died */
int iso_shim_poll_fd(void *terminal);

/* Pause forwarding while the broker passes copies of the parser fds.
   Finish resumes forwarding on failure. The original fds stay owned by
   the shim until term_free, including on successful migration. */
bool iso_shim_begin_handoff(void *terminal, int *control_fd_out, int *shm_fd_out,
                            pid_t *child_out, uint16_t *columns_out, uint16_t *rows_out);
void iso_shim_finish_handoff(void *terminal, bool transferred);
/* preset consumed by the next term_new: adopt an existing parser instead
   of spawning one — used when this window receives a migrated tab */
void iso_shim_set_adopt(int control_fd, int shm_fd, pid_t child,
                        uint16_t columns, uint16_t rows);
void iso_shim_discard_adopt(void);

#endif
