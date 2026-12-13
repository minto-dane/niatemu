#include "platform/ui_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void default_keybinding(UiConfig *config, unsigned index, uint32_t key, UiAction action)
{
    config->keybindings[index] = (UiKeyBinding){
        .key = key,
        .modifiers = (uint8_t)(UI_KEY_MODIFIER_CTRL | UI_KEY_MODIFIER_SHIFT),
        .action = action,
    };
}

void ui_config_defaults(UiConfig *config)
{
    *config = (UiConfig){
        .font_size = 14,
        .minimum_contrast_x10 = 10,
        .window_columns = 80,
        .window_rows = 24,
        .font_family = "monospace",
        .ligatures = true,
        .foreground = {0xd4, 0xd8, 0xe0},
        .background = {0x18, 0x1a, 0x21},
        .palette = {
            {0x2a, 0x2e, 0x38}, {0xcf, 0x7b, 0x82}, {0x96, 0xb0, 0x7e}, {0xd0, 0xac, 0x72},
            {0x7f, 0xa0, 0xc8}, {0xae, 0x8f, 0xbe}, {0x82, 0xb4, 0xaf}, {0xc4, 0xc9, 0xd4},
            {0x62, 0x68, 0x78}, {0xe2, 0x96, 0x9c}, {0xac, 0xc6, 0x94}, {0xe0, 0xc2, 0x8a},
            {0x98, 0xb6, 0xda}, {0xc4, 0xa6, 0xd2}, {0x98, 0xc8, 0xc2}, {0xe8, 0xec, 0xf4},
        },
        .inactive_dim_alpha = 60,
        .window_padding_x = 6,
        .window_padding_y = 4,
        .scrollback_lines = 1000,
        .bell_mode = UI_BELL_VISUAL,
        .osc52_mode = UI_OSC52_DISABLED,
        .paste_multiline_mode = UI_PASTE_MULTILINE_CONFIRM,
        .copy_on_select = false,
        .shell_integration = true,
        .remote_control = false,
        .opacity = 1.0f,
        .quake_mode = false,
        .pager = "less -R",
    };
    default_keybinding(config, 0, ' ', UI_ACTION_VI_TOGGLE);
    default_keybinding(config, 1, 'f', UI_ACTION_SEARCH_TOGGLE);
    default_keybinding(config, 2, 's', UI_ACTION_SAVE_WORKSPACE);
    default_keybinding(config, 3, 't', UI_ACTION_NEW_TAB);
    default_keybinding(config, 4, 'w', UI_ACTION_CLOSE_TAB);
    default_keybinding(config, 5, 'c', UI_ACTION_COPY);
    default_keybinding(config, 6, 'v', UI_ACTION_PASTE);
    default_keybinding(config, 7, 'z', UI_ACTION_PROMPT_PREVIOUS);
    default_keybinding(config, 8, 'x', UI_ACTION_PROMPT_NEXT);
    default_keybinding(config, 9, 'o', UI_ACTION_URL_HINTS);
    default_keybinding(config, 10, 0x10000004u, UI_ACTION_MOVE_TAB_LEFT);
    default_keybinding(config, 11, 0x10000005u, UI_ACTION_MOVE_TAB_RIGHT);
    config->keybindings[12] = (UiKeyBinding){.key = 0x10000006u, .modifiers = 0, .action = UI_ACTION_FULLSCREEN_TOGGLE};
    default_keybinding(config, 13, 'g', UI_ACTION_COPY_LAST_COMMAND_OUTPUT);
    default_keybinding(config, 14, 'e', UI_ACTION_EXPORT_SCROLLBACK);
    default_keybinding(config, 15, 'p', UI_ACTION_SCROLLBACK_PAGER);
    default_keybinding(config, 16, '+', UI_ACTION_FONT_ZOOM_IN);
    default_keybinding(config, 17, '-', UI_ACTION_FONT_ZOOM_OUT);
    default_keybinding(config, 18, '0', UI_ACTION_FONT_ZOOM_RESET);
    default_keybinding(config, 19, '=', UI_ACTION_FONT_ZOOM_IN);
    default_keybinding(config, 20, 'd', UI_ACTION_SPLIT_RIGHT);
    default_keybinding(config, 21, 'j', UI_ACTION_SPLIT_DOWN);
    default_keybinding(config, 22, 'n', UI_ACTION_FOCUS_NEXT_PANE);
    config->keybindings[23] = (UiKeyBinding){.key = 0x10000003u, .modifiers = UI_KEY_MODIFIER_CTRL | UI_KEY_MODIFIER_ALT, .action = UI_ACTION_FOCUS_PANE_LEFT};
    config->keybindings[24] = (UiKeyBinding){.key = 0x10000002u, .modifiers = UI_KEY_MODIFIER_CTRL | UI_KEY_MODIFIER_ALT, .action = UI_ACTION_FOCUS_PANE_RIGHT};
    config->keybindings[25] = (UiKeyBinding){.key = 0x10000007u, .modifiers = UI_KEY_MODIFIER_CTRL | UI_KEY_MODIFIER_ALT, .action = UI_ACTION_FOCUS_PANE_UP};
    config->keybindings[26] = (UiKeyBinding){.key = 0x10000008u, .modifiers = UI_KEY_MODIFIER_CTRL | UI_KEY_MODIFIER_ALT, .action = UI_ACTION_FOCUS_PANE_DOWN};
    config->keybindings[27] = (UiKeyBinding){.key = 0x10000002u, .modifiers = UI_KEY_MODIFIER_CTRL | UI_KEY_MODIFIER_ALT | UI_KEY_MODIFIER_SHIFT, .action = UI_ACTION_RESIZE_PANE_WIDER};
    config->keybindings[28] = (UiKeyBinding){.key = 0x10000003u, .modifiers = UI_KEY_MODIFIER_CTRL | UI_KEY_MODIFIER_ALT | UI_KEY_MODIFIER_SHIFT, .action = UI_ACTION_RESIZE_PANE_NARROWER};
    config->keybindings[29] = (UiKeyBinding){.key = 0x10000008u, .modifiers = UI_KEY_MODIFIER_CTRL | UI_KEY_MODIFIER_ALT | UI_KEY_MODIFIER_SHIFT, .action = UI_ACTION_RESIZE_PANE_TALLER};
    config->keybindings[30] = (UiKeyBinding){.key = 0x10000007u, .modifiers = UI_KEY_MODIFIER_CTRL | UI_KEY_MODIFIER_ALT | UI_KEY_MODIFIER_SHIFT, .action = UI_ACTION_RESIZE_PANE_SHORTER};
    config->keybindings[31] = (UiKeyBinding){.key = (uint32_t)'m', .modifiers = UI_KEY_MODIFIER_CTRL | UI_KEY_MODIFIER_SHIFT, .action = UI_ACTION_NEW_WINDOW};
    default_keybinding(config, 32, 'u', UI_ACTION_UNICODE_INPUT);
    default_keybinding(config, 33, 'y', UI_ACTION_ZOOM_TOGGLE);
    default_keybinding(config, 34, 'b', UI_ACTION_TAB_DETACH);
    default_keybinding(config, 35, 'r', UI_ACTION_TAB_MERGE);
    default_keybinding(config, 36, ',', UI_ACTION_SETTINGS_TOGGLE);
    default_keybinding(config, 37, 'a', UI_ACTION_TAB_RENAME);
    default_keybinding(config, 38, 'l', UI_ACTION_TAB_REOPEN);
    config->keybinding_count = 39;
}

static char *trim(char *text)
{
    while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n') text++;
    size_t length = strlen(text);
    while (length != 0 && (text[length - 1] == ' ' || text[length - 1] == '\t' ||
                           text[length - 1] == '\r' || text[length - 1] == '\n')) {
        text[--length] = '\0';
    }
    return text;
}

static bool parse_color(const char *text, uint8_t color[3])
{
    if (text[0] != '#' || strlen(text) != 7) {
        return false;
    }
    unsigned value = 0;
    for (size_t i = 1; i < 7; i++) {
        char c = text[i];
        unsigned digit;
        if (c >= '0' && c <= '9') digit = (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') digit = (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') digit = (unsigned)(c - 'A' + 10);
        else return false;
        value = value * 16u + digit;
    }
    color[0] = (uint8_t)((value >> 16) & 0xffu);
    color[1] = (uint8_t)((value >> 8) & 0xffu);
    color[2] = (uint8_t)(value & 0xffu);
    return true;
}

static bool parse_unsigned(const char *text, unsigned minimum, unsigned maximum, unsigned *out)
{
    if (*text == '\0') return false;
    unsigned value = 0;
    for (const char *p = text; *p != '\0'; p++) {
        if (*p < '0' || *p > '9') return false;
        unsigned digit = (unsigned)(*p - '0');
        if (value > (maximum - digit) / 10u) return false;
        value = value * 10u + digit;
    }
    if (value < minimum) return false;
    *out = value;
    return true;
}

/* Well-known color schemes; values from their canonical publications. */
const UiTheme UI_THEMES[] = {
    { "solarized-dark",
      {0x83, 0x94, 0x96}, {0x00, 0x2b, 0x36},
      {{0x07,0x36,0x42},{0xdc,0x32,0x2f},{0x85,0x99,0x00},{0xb5,0x89,0x00},
       {0x26,0x8b,0xd2},{0xd3,0x36,0x82},{0x2a,0xa1,0x98},{0xee,0xe8,0xd5},
       {0x00,0x2b,0x36},{0xcb,0x4b,0x16},{0x58,0x6e,0x75},{0x65,0x7b,0x83},
       {0x83,0x94,0x96},{0x6c,0x71,0xc4},{0x93,0xa1,0xa1},{0xfd,0xf6,0xe3}} },
    { "solarized-light",
      {0x65,0x7b,0x83}, {0xfd,0xf6,0xe3},
      {{0x07,0x36,0x42},{0xdc,0x32,0x2f},{0x85,0x99,0x00},{0xb5,0x89,0x00},
       {0x26,0x8b,0xd2},{0xd3,0x36,0x82},{0x2a,0xa1,0x98},{0xee,0xe8,0xd5},
       {0x00,0x2b,0x36},{0xcb,0x4b,0x16},{0x58,0x6e,0x75},{0x65,0x7b,0x83},
       {0x83,0x94,0x96},{0x6c,0x71,0xc4},{0x93,0xa1,0xa1},{0xfd,0xf6,0xe3}} },
    { "gruvbox-dark",
      {0xeb,0xdb,0xb2}, {0x28,0x28,0x28},
      {{0x28,0x28,0x28},{0xcc,0x24,0x1d},{0x98,0x97,0x1a},{0xd7,0x99,0x21},
       {0x45,0x85,0x88},{0xb1,0x62,0x86},{0x68,0x9d,0x6a},{0xa8,0x99,0x84},
       {0x92,0x83,0x74},{0xfb,0x49,0x34},{0xb8,0xbb,0x26},{0xfa,0xbd,0x2f},
       {0x83,0xa5,0x98},{0xd3,0x86,0x9b},{0x8e,0xc0,0x7c},{0xeb,0xdb,0xb2}} },
    { "dracula",
      {0xf8,0xf8,0xf2}, {0x28,0x2a,0x36},
      {{0x21,0x22,0x2c},{0xff,0x55,0x55},{0x50,0xfa,0x7b},{0xf1,0xfa,0x8c},
       {0xbd,0x93,0xf9},{0xff,0x79,0xc6},{0x8b,0xe9,0xfd},{0xf8,0xf8,0xf2},
       {0x62,0x72,0xa4},{0xff,0x6e,0x6e},{0x69,0xff,0x94},{0xff,0xff,0xa5},
       {0xd6,0xac,0xff},{0xff,0x92,0xdf},{0xa4,0xff,0xff},{0xff,0xff,0xff}} },
    { "nord",
      {0xd8,0xde,0xe9}, {0x2e,0x34,0x40},
      {{0x3b,0x42,0x52},{0xbf,0x61,0x6a},{0xa3,0xbe,0x8c},{0xeb,0xcb,0x8b},
       {0x81,0xa1,0xc1},{0xb4,0x8e,0xad},{0x88,0xc0,0xd0},{0xe5,0xe9,0xf0},
       {0x4c,0x56,0x6a},{0xbf,0x61,0x6a},{0xa3,0xbe,0x8c},{0xeb,0xcb,0x8b},
       {0x81,0xa1,0xc1},{0xb4,0x8e,0xad},{0x8f,0xbc,0xbb},{0xec,0xef,0xf4}} },
    { "tokyo-night",
      {0xc0,0xca,0xf5}, {0x1a,0x1b,0x26},
      {{0x15,0x16,0x1e},{0xf7,0x76,0x8e},{0x9e,0xce,0x6a},{0xe0,0xaf,0x68},
       {0x7a,0xa2,0xf7},{0xbb,0x9a,0xf7},{0x7d,0xcf,0xff},{0xa9,0xb1,0xd6},
       {0x41,0x48,0x68},{0xf7,0x76,0x8e},{0x9e,0xce,0x6a},{0xe0,0xaf,0x68},
       {0x7a,0xa2,0xf7},{0xbb,0x9a,0xf7},{0x7d,0xcf,0xff},{0xc0,0xca,0xf5}} },
    { "monokai",
      {0xf8,0xf8,0xf2}, {0x27,0x28,0x22},
      {{0x27,0x28,0x22},{0xf9,0x26,0x72},{0xa6,0xe2,0x2e},{0xf4,0xbf,0x75},
       {0x66,0xd9,0xef},{0xae,0x81,0xff},{0xa1,0xef,0xe4},{0xf8,0xf8,0xf2},
       {0x75,0x71,0x5e},{0xf9,0x26,0x72},{0xa6,0xe2,0x2e},{0xf4,0xbf,0x75},
       {0x66,0xd9,0xef},{0xae,0x81,0xff},{0xa1,0xef,0xe4},{0xf9,0xf8,0xf5}} },
};

void ui_config_apply_theme(UiConfig *config, const char *name)
{
    for (size_t index = 0; index < UI_THEMES_COUNT; index++) {
        if (strcmp(UI_THEMES[index].name, name) == 0) {
            memcpy(config->foreground, UI_THEMES[index].foreground, sizeof(config->foreground));
            memcpy(config->background, UI_THEMES[index].background, sizeof(config->background));
            memcpy(config->palette, UI_THEMES[index].palette, sizeof(config->palette));
            return;
        }
    }
}

static bool parse_action(const char *text, UiAction *action)
{
    struct ActionName { const char *name; UiAction action; };
    static const struct ActionName names[] = {
        {"vi_toggle", UI_ACTION_VI_TOGGLE},
        {"search_toggle", UI_ACTION_SEARCH_TOGGLE},
        {"save_workspace", UI_ACTION_SAVE_WORKSPACE},
        {"new_tab", UI_ACTION_NEW_TAB},
        {"close_tab", UI_ACTION_CLOSE_TAB},
        {"next_tab", UI_ACTION_NEXT_TAB},
        {"previous_tab", UI_ACTION_PREVIOUS_TAB},
        {"copy", UI_ACTION_COPY},
        {"theme_toggle", UI_ACTION_THEME_TOGGLE},
        {"contrast_cycle", UI_ACTION_CONTRAST_CYCLE},
        {"profile_next", UI_ACTION_PROFILE_NEXT},
        {"settings", UI_ACTION_SETTINGS_TOGGLE},
        {"quake_toggle", UI_ACTION_QUAKE_TOGGLE},
        {"paste", UI_ACTION_PASTE},
        {"prompt_previous", UI_ACTION_PROMPT_PREVIOUS},
        {"prompt_next", UI_ACTION_PROMPT_NEXT},
        {"url_hints", UI_ACTION_URL_HINTS},
        {"move_tab_left", UI_ACTION_MOVE_TAB_LEFT},
        {"move_tab_right", UI_ACTION_MOVE_TAB_RIGHT},
        {"fullscreen_toggle", UI_ACTION_FULLSCREEN_TOGGLE},
        {"copy_last_command_output", UI_ACTION_COPY_LAST_COMMAND_OUTPUT},
        {"export_scrollback", UI_ACTION_EXPORT_SCROLLBACK},
        {"scrollback_pager", UI_ACTION_SCROLLBACK_PAGER},
        {"font_zoom_in", UI_ACTION_FONT_ZOOM_IN},
        {"font_zoom_out", UI_ACTION_FONT_ZOOM_OUT},
        {"font_zoom_reset", UI_ACTION_FONT_ZOOM_RESET},
        {"split_right", UI_ACTION_SPLIT_RIGHT},
        {"split_down", UI_ACTION_SPLIT_DOWN},
        {"focus_next_pane", UI_ACTION_FOCUS_NEXT_PANE},
        {"focus_pane_left", UI_ACTION_FOCUS_PANE_LEFT},
        {"focus_pane_right", UI_ACTION_FOCUS_PANE_RIGHT},
        {"focus_pane_up", UI_ACTION_FOCUS_PANE_UP},
        {"focus_pane_down", UI_ACTION_FOCUS_PANE_DOWN},
        {"resize_pane_wider", UI_ACTION_RESIZE_PANE_WIDER},
        {"resize_pane_narrower", UI_ACTION_RESIZE_PANE_NARROWER},
        {"resize_pane_taller", UI_ACTION_RESIZE_PANE_TALLER},
        {"resize_pane_shorter", UI_ACTION_RESIZE_PANE_SHORTER},
        {"new_window", UI_ACTION_NEW_WINDOW},
        {"crash_log_view", UI_ACTION_CRASH_LOG_VIEW},
        {"erase_all_data", UI_ACTION_ERASE_ALL_DATA},
        {"unicode_input", UI_ACTION_UNICODE_INPUT},
        {"zoom_toggle", UI_ACTION_ZOOM_TOGGLE},
        /* binding a key to none unbinds it: the entry still shadows the
           default bound to the same key+modifiers, and dispatch treats
           UI_ACTION_NONE as pass-through to the terminal */
        {"tab_detach", UI_ACTION_TAB_DETACH},
        {"tab_merge", UI_ACTION_TAB_MERGE},
        {"tab_rename", UI_ACTION_TAB_RENAME},
        {"tab_reopen", UI_ACTION_TAB_REOPEN},
        {"none", UI_ACTION_NONE},
    };
    for (size_t index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
        if (strcmp(text, names[index].name) == 0) {
            *action = names[index].action;
            return true;
        }
    }
    return false;
}

static bool parse_key_name(const char *text, uint32_t *key)
{
    if (strlen(text) == 1 && text[0] >= 32 && text[0] <= 126) {
        *key = (uint32_t)(unsigned char)text[0];
        if (*key >= 'A' && *key <= 'Z') *key += (uint32_t)('a' - 'A');
        return true;
    }
    if (strcmp(text, "space") == 0) *key = ' ';
    else if (strcmp(text, "insert") == 0) *key = 0x10000001u;
    else if (strcmp(text, "right") == 0) *key = 0x10000002u;
    else if (strcmp(text, "left") == 0) *key = 0x10000003u;
    else if (strcmp(text, "pageup") == 0) *key = 0x10000004u;
    else if (strcmp(text, "pagedown") == 0) *key = 0x10000005u;
    else if (strcmp(text, "f11") == 0) *key = 0x10000006u;
    else if (strcmp(text, "up") == 0) *key = 0x10000007u;
    else if (strcmp(text, "down") == 0) *key = 0x10000008u;
    else return false;
    return true;
}

static bool parse_keybinding(const char *text, UiKeyBinding *binding)
{
    char combo[128];
    const char *equals = strchr(text, '=');
    if (equals == NULL || (size_t)(equals - text) >= sizeof(combo)) return false;
    memcpy(combo, text, (size_t)(equals - text));
    combo[equals - text] = '\0';
    if (!parse_action(equals + 1, &binding->action)) return false;
    binding->modifiers = 0;
    char key_name[32] = {0};
    const char *part = combo;
    while (*part != '\0') {
        const char *plus = strchr(part, '+');
        size_t length = plus == NULL ? strlen(part) : (size_t)(plus - part);
        char token[32];
        if (length == 0 || length >= sizeof(token)) return false;
        memcpy(token, part, length);
        token[length] = '\0';
        if (strcmp(token, "ctrl") == 0) binding->modifiers |= UI_KEY_MODIFIER_CTRL;
        else if (strcmp(token, "shift") == 0) binding->modifiers |= UI_KEY_MODIFIER_SHIFT;
        else if (strcmp(token, "alt") == 0) binding->modifiers |= UI_KEY_MODIFIER_ALT;
        else {
            if (key_name[0] != '\0') return false;
            memcpy(key_name, token, length + 1u);
        }
        if (plus == NULL) break;
        part = plus + 1;
    }
    return key_name[0] != '\0' && parse_key_name(key_name, &binding->key);
}

UiAction ui_config_action_for_key(const UiConfig *config, uint32_t key,
                                  bool ctrl, bool shift, bool alt)
{
    if (config == NULL) return UI_ACTION_NONE;
    uint8_t modifiers = (uint8_t)((ctrl ? UI_KEY_MODIFIER_CTRL : 0u) |
                                  (shift ? UI_KEY_MODIFIER_SHIFT : 0u) |
                                  (alt ? UI_KEY_MODIFIER_ALT : 0u));
    if (key >= 'A' && key <= 'Z') key += (uint32_t)('a' - 'A');
    for (unsigned index = 0; index < config->keybinding_count; index++) {
        const UiKeyBinding *binding = &config->keybindings[index];
        if (binding->key == key && binding->modifiers == modifiers) return binding->action;
    }
    return UI_ACTION_NONE;
}

bool ui_config_load_file(UiConfig *config, const char *path)
{
    FILE *file = fopen(path, "re");
    if (file == NULL) {
        return false;
    }
    UiConfig parsed;
    ui_config_defaults(&parsed);
    bool valid = true;
    char line[512];
    while (fgets(line, sizeof(line), file) != NULL) {
        char *text = trim(line);
        if (*text == '\0' || *text == '#' || *text == ';') {
            continue;
        }
        char *equals = strchr(text, '=');
        if (equals == NULL) {
            valid = false;
            break;
        }
        *equals = '\0';
        char *key = trim(text);
        char *value = trim(equals + 1);
        if (strcmp(key, "minimum_contrast") == 0) {
            valid = parse_unsigned(value, 10, 210, &parsed.minimum_contrast_x10);
        } else if (strcmp(key, "window_columns") == 0) {
            valid = parse_unsigned(value, 20, 500, &parsed.window_columns);
        } else if (strcmp(key, "window_rows") == 0) {
            valid = parse_unsigned(value, 4, 200, &parsed.window_rows);
        } else if (strcmp(key, "font_size") == 0) {
            valid = parse_unsigned(value, 6, 48, &parsed.font_size);
        } else if (strcmp(key, "font_family") == 0) {
            valid = strlen(value) < sizeof(parsed.font_family);
            if (valid) memcpy(parsed.font_family, value, strlen(value) + 1u);
        } else if (strcmp(key, "ligatures") == 0) {
            if (strcmp(value, "enabled") == 0) parsed.ligatures = true;
            else if (strcmp(value, "disabled") == 0) parsed.ligatures = false;
            else valid = false;
        } else if (strcmp(key, "theme") == 0) {
            bool found = false;
            for (size_t ti = 0; ti < UI_THEMES_COUNT; ti++) {
                if (strcmp(UI_THEMES[ti].name, value) == 0) found = true;
            }
            valid = found;
            if (valid) ui_config_apply_theme(&parsed, value);
        } else if (strncmp(key, "profile.", 8) == 0) {
            /* profile.NAME.KEY syntax */
            char pname[UI_PROFILE_NAME_LEN] = {0};
            const char *rest = key + 8;
            const char *dot = strchr(rest, '.');
            valid = dot != NULL && (size_t)(dot - rest) < sizeof(pname);
            UiProfile *profile = NULL;
            if (valid) {
                memcpy(pname, rest, (size_t)(dot - rest));
                for (unsigned pi = 0; pi < parsed.profile_count; pi++) {
                    if (parsed.profiles[pi].active && strcmp(parsed.profiles[pi].name, pname) == 0) {
                        profile = &parsed.profiles[pi];
                        break;
                    }
                }
                if (profile == NULL && parsed.profile_count < UI_MAX_PROFILES) {
                    profile = &parsed.profiles[parsed.profile_count++];
                    memset(profile, 0, sizeof(*profile));
                    profile->active = true;
                    snprintf(profile->name, sizeof(profile->name), "%s", pname);
                }
                valid = profile != NULL;
            }
            if (valid) {
                const char *sub = dot + 1;
                if (strcmp(sub, "theme") == 0) {
                    bool found = false;
                    for (size_t ti = 0; ti < UI_THEMES_COUNT; ti++) {
                        if (strcmp(UI_THEMES[ti].name, value) == 0) {
                            found = true;
                            memcpy(profile->foreground, UI_THEMES[ti].foreground, sizeof(profile->foreground));
                            memcpy(profile->background, UI_THEMES[ti].background, sizeof(profile->background));
                            memcpy(profile->palette, UI_THEMES[ti].palette, sizeof(profile->palette));
                            profile->has_colors = true;
                        }
                    }
                    valid = found;
                    if (valid) {
                        profile->has_theme = true;
                        snprintf(profile->theme, sizeof(profile->theme), "%s", value);
                    }
                } else if (strcmp(sub, "font_size") == 0) {
                    valid = parse_unsigned(value, 6, 48, &profile->font_size);
                } else if (strcmp(sub, "shell") == 0) {
                    valid = strlen(value) < sizeof(profile->shell) && value[0] == '/';
                    if (valid) snprintf(profile->shell, sizeof(profile->shell), "%s", value);
                } else if (strcmp(sub, "foreground") == 0) {
                    valid = parse_color(value, profile->foreground);
                    profile->has_colors = true;
                } else if (strcmp(sub, "background") == 0) {
                    valid = parse_color(value, profile->background);
                    profile->has_colors = true;
                } else if (strncmp(sub, "color", 5) == 0) {
                    unsigned cindex = 0;
                    valid = parse_unsigned(sub + 5, 0, 15, &cindex) && parse_color(value, profile->palette[cindex]);
                    profile->has_colors = true;
                } else {
                    valid = false;
                }
            }
        } else if (strcmp(key, "foreground") == 0) {
            valid = parse_color(value, parsed.foreground);
        } else if (strcmp(key, "background") == 0) {
            valid = parse_color(value, parsed.background);
        } else if (strncmp(key, "color", 5) == 0) {
            unsigned index = 0;
            valid = parse_unsigned(key + 5, 0, 15, &index) &&
                    parse_color(value, parsed.palette[index]);
        } else if (strcmp(key, "inactive_dim_alpha") == 0) {
            valid = parse_unsigned(value, 0, 200, &parsed.inactive_dim_alpha);
        } else if (strcmp(key, "window_padding_x") == 0) {
            valid = parse_unsigned(value, 0, 100, &parsed.window_padding_x);
        } else if (strcmp(key, "window_padding_y") == 0) {
            valid = parse_unsigned(value, 0, 100, &parsed.window_padding_y);
        } else if (strcmp(key, "scrollback_lines") == 0) {
            valid = parse_unsigned(value, 0, 10000, &parsed.scrollback_lines);
        } else if (strcmp(key, "history_file") == 0) {
            valid = strlen(value) < sizeof(parsed.history_file);
            if (valid) {
                memcpy(parsed.history_file, value, strlen(value) + 1u);
            }
        } else if (strcmp(key, "session_file") == 0) {
            valid = strlen(value) < sizeof(parsed.session_file);
            if (valid) {
                memcpy(parsed.session_file, value, strlen(value) + 1u);
            }
        } else if (strcmp(key, "serial_device") == 0) {
            valid = strlen(value) < sizeof(parsed.serial_device) &&
                    strchr(value, '|') == NULL && strchr(value, ';') == NULL &&
                    strchr(value, '&') == NULL && strchr(value, '`') == NULL &&
                    strstr(value, "$(") == NULL;
            if (valid) {
                memcpy(parsed.serial_device, value, strlen(value) + 1u);
            }
        } else if (strcmp(key, "scrollback_export_file") == 0) {
            valid = strlen(value) < sizeof(parsed.scrollback_export_file);
            if (valid) {
                memcpy(parsed.scrollback_export_file, value, strlen(value) + 1u);
            }
        } else if (strcmp(key, "pager") == 0) {
            valid = strlen(value) < sizeof(parsed.pager) && strchr(value, ';') == NULL &&
                    strchr(value, '|') == NULL && strchr(value, '&') == NULL && strchr(value, '`') == NULL &&
                    strstr(value, "$(") == NULL;
            if (valid) {
                memcpy(parsed.pager, value, strlen(value) + 1u);
            }
        } else if (strcmp(key, "keybind") == 0) {
            /* merge semantics: a custom binding overrides the default bound to
               the same key+modifiers and is appended otherwise. wiping the
               defaults here used to make every menu entry dead — menu actions
               partially dispatch through the binding table — and stripped
               users of dozens of shortcuts they never asked to remove. */
            valid = true;
            UiKeyBinding binding = {0};
            valid = parse_keybinding(value, &binding);
            if (valid) {
                bool replaced = false;
                for (unsigned index = 0; index < parsed.keybinding_count; index++) {
                    if (parsed.keybindings[index].key == binding.key &&
                        parsed.keybindings[index].modifiers == binding.modifiers) {
                        parsed.keybindings[index] = binding;
                        replaced = true;
                        break;
                    }
                }
                if (!replaced) {
                    valid = parsed.keybinding_count < UI_MAX_KEYBINDINGS;
                    if (valid) parsed.keybindings[parsed.keybinding_count++] = binding;
                }
            }
        } else if (strcmp(key, "copy_on_select") == 0) {
            if (strcmp(value, "enabled") == 0) parsed.copy_on_select = true;
            else if (strcmp(value, "disabled") == 0) parsed.copy_on_select = false;
            else valid = false;
        } else if (strcmp(key, "shell_integration") == 0) {
            if (strcmp(value, "enabled") == 0) parsed.shell_integration = true;
            else if (strcmp(value, "disabled") == 0) parsed.shell_integration = false;
            else valid = false;
        } else if (strcmp(key, "remote_control") == 0) {
            if (strcmp(value, "enabled") == 0) parsed.remote_control = true;
            else if (strcmp(value, "disabled") == 0) parsed.remote_control = false;
            else valid = false;
        } else if (strcmp(key, "quake") == 0) {
            /* parse into the staging struct like every other key: writing
               the live config mid-parse breaks the atomicity guarantee —
               a file with a valid quake line followed by garbage would
               apply the quake change even though the file is rejected */
            if (strcmp(value, "enabled") == 0 || strcmp(value, "true") == 0 || strcmp(value, "1") == 0) {
                parsed.quake_mode = true;
            } else if (strcmp(value, "disabled") == 0 || strcmp(value, "false") == 0 || strcmp(value, "0") == 0) {
                parsed.quake_mode = false;
            } else {
                valid = false;
            }
        } else if (strcmp(key, "opacity") == 0) {
            char *end = NULL;
            float opacity = strtof(value, &end);
            if (end != value && *end == '\0' && opacity >= 0.2f && opacity <= 1.0f) parsed.opacity = opacity;
            else valid = false;
        } else if (strcmp(key, "bell") == 0) {
            if (strcmp(value, "visual") == 0) parsed.bell_mode = UI_BELL_VISUAL;
            else if (strcmp(value, "none") == 0) parsed.bell_mode = UI_BELL_NONE;
            else valid = false;
        } else if (strcmp(key, "osc52") == 0) {
            if (strcmp(value, "disabled") == 0) parsed.osc52_mode = UI_OSC52_DISABLED;
            else if (strcmp(value, "enabled") == 0) parsed.osc52_mode = UI_OSC52_ENABLED;
            else if (strcmp(value, "confirm") == 0) parsed.osc52_mode = UI_OSC52_CONFIRM;
            else valid = false;
        } else if (strcmp(key, "paste_multiline") == 0) {
            if (strcmp(value, "confirm") == 0) parsed.paste_multiline_mode = UI_PASTE_MULTILINE_CONFIRM;
            else if (strcmp(value, "allow") == 0) parsed.paste_multiline_mode = UI_PASTE_MULTILINE_ALLOW;
            else valid = false;
        } else {
            valid = false;
        }
        if (!valid) {
            break;
        }
    }
    bool read_error = ferror(file) != 0;
    fclose(file);
    if (!valid || read_error) {
        return false;
    }
    *config = parsed;
    return true;
}

bool ui_config_load_default(UiConfig *config)
{
    const char *override_path = getenv("NIATEMU_CONFIG");
    if (override_path != NULL && *override_path != '\0') {
        return ui_config_load_file(config, override_path);
    }
    const char *base = getenv("XDG_CONFIG_HOME");
    char path[1024];
    if (base != NULL && *base != '\0') {
        int length = snprintf(path, sizeof(path), "%s/niatemu/config.ini", base);
        if (length <= 0 || (size_t)length >= sizeof(path)) return false;
    } else {
        const char *home = getenv("HOME");
        if (home == NULL || *home == '\0') return false;
        int length = snprintf(path, sizeof(path), "%s/.config/niatemu/config.ini", home);
        if (length <= 0 || (size_t)length >= sizeof(path)) return false;
    }
    return ui_config_load_file(config, path);
}
