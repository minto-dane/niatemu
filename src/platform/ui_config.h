#ifndef NIATEMU_PLATFORM_UI_CONFIG_H
#define NIATEMU_PLATFORM_UI_CONFIG_H

#include <stdbool.h>
#include <stdint.h>

typedef enum UiBellMode {
    UI_BELL_VISUAL = 0,
    UI_BELL_NONE,
} UiBellMode;

typedef enum UiOsc52Mode {
    UI_OSC52_DISABLED = 0,
    UI_OSC52_ENABLED,
    UI_OSC52_CONFIRM,
} UiOsc52Mode;

typedef enum UiPasteMultilineMode {
    UI_PASTE_MULTILINE_CONFIRM = 0,
    UI_PASTE_MULTILINE_ALLOW,
} UiPasteMultilineMode;

typedef enum UiAction {
    UI_ACTION_NONE = 0,
    UI_ACTION_VI_TOGGLE,
    UI_ACTION_SEARCH_TOGGLE,
    UI_ACTION_SAVE_WORKSPACE,
    UI_ACTION_NEW_TAB,
    UI_ACTION_CLOSE_TAB,
    UI_ACTION_NEXT_TAB,
    UI_ACTION_PREVIOUS_TAB,
    UI_ACTION_COPY,
    UI_ACTION_PASTE,
    UI_ACTION_PROMPT_PREVIOUS,
    UI_ACTION_PROMPT_NEXT,
    UI_ACTION_URL_HINTS,
    UI_ACTION_MOVE_TAB_LEFT,
    UI_ACTION_MOVE_TAB_RIGHT,
    UI_ACTION_FULLSCREEN_TOGGLE,
    UI_ACTION_COPY_LAST_COMMAND_OUTPUT,
    UI_ACTION_EXPORT_SCROLLBACK,
    UI_ACTION_SCROLLBACK_PAGER,
    UI_ACTION_FONT_ZOOM_IN,
    UI_ACTION_FONT_ZOOM_OUT,
    UI_ACTION_FONT_ZOOM_RESET,
    UI_ACTION_SPLIT_RIGHT,
    UI_ACTION_SPLIT_DOWN,
    UI_ACTION_FOCUS_NEXT_PANE,
    UI_ACTION_FOCUS_PANE_LEFT,
    UI_ACTION_FOCUS_PANE_RIGHT,
    UI_ACTION_FOCUS_PANE_UP,
    UI_ACTION_FOCUS_PANE_DOWN,
    UI_ACTION_RESIZE_PANE_WIDER,
    UI_ACTION_RESIZE_PANE_NARROWER,
    UI_ACTION_RESIZE_PANE_TALLER,
    UI_ACTION_RESIZE_PANE_SHORTER,
    UI_ACTION_NEW_WINDOW,
    UI_ACTION_UNICODE_INPUT,
    UI_ACTION_ZOOM_TOGGLE,
    UI_ACTION_THEME_TOGGLE,
    UI_ACTION_CONTRAST_CYCLE,
    UI_ACTION_PROFILE_NEXT,
    UI_ACTION_SETTINGS_TOGGLE,
    UI_ACTION_QUAKE_TOGGLE,
    UI_ACTION_TAB_DETACH,
    UI_ACTION_TAB_MERGE,
    UI_ACTION_TAB_RENAME,
    UI_ACTION_TAB_REOPEN,
    UI_ACTION_CRASH_LOG_VIEW,
    UI_ACTION_ERASE_ALL_DATA,
} UiAction;

typedef struct UiKeyBinding {
    uint32_t key;
    uint8_t modifiers;
    UiAction action;
} UiKeyBinding;

#define UI_KEY_MODIFIER_CTRL 1u
#define UI_KEY_MODIFIER_SHIFT 2u
#define UI_KEY_MODIFIER_ALT 4u
#define UI_MAX_KEYBINDINGS 40u

typedef struct UiTheme {
    const char *name;
    uint8_t foreground[3];
    uint8_t background[3];
    uint8_t palette[16][3];
} UiTheme;

extern const UiTheme UI_THEMES[];
#define UI_THEMES_COUNT 7u

#define UI_MAX_PROFILES 8u
#define UI_PROFILE_NAME_LEN 32u

typedef struct UiProfile {
    char name[UI_PROFILE_NAME_LEN];
    bool active;
    bool has_theme;
    char theme[32];
    unsigned font_size;
    char shell[256];
    uint8_t foreground[3];
    uint8_t background[3];
    uint8_t palette[16][3];
    bool has_colors;
} UiProfile;

typedef struct UiConfig {
    unsigned font_size;
    unsigned minimum_contrast_x10;
    unsigned window_columns;
    unsigned window_rows;
    char font_family[128];
    bool ligatures;
    uint8_t foreground[3];
    uint8_t background[3];
    uint8_t palette[16][3];
    unsigned inactive_dim_alpha;
    unsigned window_padding_x;
    unsigned window_padding_y;
    unsigned scrollback_lines;
    char history_file[512];
    char session_file[512];
    char serial_device[256];
    char scrollback_export_file[512];
    char pager[128];
    UiBellMode bell_mode;
    UiOsc52Mode osc52_mode;
    UiPasteMultilineMode paste_multiline_mode;
    bool copy_on_select;
    bool shell_integration;
    bool remote_control;
    float opacity;
    bool quake_mode;
    UiProfile profiles[UI_MAX_PROFILES];
    unsigned profile_count;
    UiKeyBinding keybindings[UI_MAX_KEYBINDINGS];
    unsigned keybinding_count;
} UiConfig;

void ui_config_defaults(UiConfig *config);
bool ui_config_load_file(UiConfig *config, const char *path);
bool ui_config_load_default(UiConfig *config);
UiAction ui_config_action_for_key(const UiConfig *config, uint32_t key,
                                  bool ctrl, bool shift, bool alt);

void ui_config_apply_theme(UiConfig *config, const char *name);

#endif
