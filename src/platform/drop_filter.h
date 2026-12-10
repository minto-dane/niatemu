#ifndef NIATEMU_PLATFORM_DROP_FILTER_H
#define NIATEMU_PLATFORM_DROP_FILTER_H

#include <stdbool.h>
#include <stddef.h>

size_t drop_filter_text(const char *dropped, bool is_file, char *destination, size_t capacity);

#endif
