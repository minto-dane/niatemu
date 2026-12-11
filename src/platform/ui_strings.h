#ifndef UI_STRINGS_H
#define UI_STRINGS_H

#include <stdbool.h>

/* Locale-aware UI string lookup. Returns the Japanese translation of the
   given English UI string when the process locale is Japanese, otherwise
   returns the input pointer unchanged. Unknown strings pass through as-is. */
const char *tr(const char *english);

/* true when the process locale selects Japanese UI strings */
bool ui_strings_japanese(void);

#endif
