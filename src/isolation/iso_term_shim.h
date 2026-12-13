#ifndef ISO_TERM_SHIM_H
#define ISO_TERM_SHIM_H

/* configuration for the link-time isolated build — see iso_term_shim.c */

/* set the parser executable path used by shim term_new spawns. call once
   at startup before the first session is created */
void iso_shim_set_broker(void *broker);
void iso_shim_set_shell_command(const char *command);
void iso_shim_set_next_command(const char *command, const char *working_directory);
void iso_shim_configure(const char *parser_path);

#endif

#include <sys/types.h>
/* input bridge fd for PosixPty.master in isolated builds */
int iso_shim_input_fd(void *terminal);
/* parser pid — the child-death token in isolated builds */
pid_t iso_shim_child_pid(void *terminal);
/* pollable fd: readable when the parser published a frame or died */
int iso_shim_poll_fd(void *terminal);
