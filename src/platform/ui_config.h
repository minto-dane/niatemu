#ifndef AEGIS_PLATFORM_UI_CONFIG_H
#define AEGIS_PLATFORM_UI_CONFIG_H

#include <stdbool.h>
#include <stdint.h>

typedef enum UiBellMode {
    UI_BELL_VISUAL = 0,
    UI_BELL_NONE,
} UiBellMode;

typedef enum UiOsc52Mode {
    UI_OSC52_DISABLED = 0,
    UI_OSC52_ENABLED,
} UiOsc52Mode;

typedef struct UiConfig {
    unsigned font_size;
    char font_family[128];
    bool ligatures;
    uint8_t foreground[3];
    uint8_t background[3];
    uint8_t palette[16][3];
    unsigned scrollback_lines;
    char history_file[512];
    char session_file[512];
    UiBellMode bell_mode;
    UiOsc52Mode osc52_mode;
} UiConfig;

void ui_config_defaults(UiConfig *config);
bool ui_config_load_file(UiConfig *config, const char *path);
bool ui_config_load_default(UiConfig *config);

#endif
