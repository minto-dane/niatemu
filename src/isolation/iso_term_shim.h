#ifndef ISO_TERM_SHIM_H
#define ISO_TERM_SHIM_H

/* configuration for the link-time isolated build — see iso_term_shim.c */

/* set the parser executable path used by shim term_new spawns. call once
   at startup before the first session is created */
void iso_shim_configure(const char *parser_path);

#endif
