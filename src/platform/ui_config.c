#include "platform/ui_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void ui_config_defaults(UiConfig *config)
{
    *config = (UiConfig){
        .font_size = 12,
        .font_family = "monospace",
        .ligatures = true,
        .foreground = {0xdd, 0xdd, 0xdd},
        .background = {0x00, 0x00, 0x00},
        .palette = {
            {0x00, 0x00, 0x00}, {0xcc, 0x00, 0x00}, {0x00, 0xcc, 0x00}, {0xcc, 0xcc, 0x00},
            {0x00, 0x00, 0xee}, {0xcc, 0x00, 0xcc}, {0x00, 0xcc, 0xcc}, {0xcc, 0xcc, 0xcc},
            {0x77, 0x77, 0x77}, {0xff, 0x00, 0x00}, {0x00, 0xff, 0x00}, {0xff, 0xff, 0x00},
            {0x5c, 0x5c, 0xff}, {0xff, 0x00, 0xff}, {0x00, 0xff, 0xff}, {0xff, 0xff, 0xff},
        },
        .scrollback_lines = 1000,
        .bell_mode = UI_BELL_VISUAL,
        .osc52_mode = UI_OSC52_DISABLED,
    };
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
        if (strcmp(key, "font_size") == 0) {
            valid = parse_unsigned(value, 6, 48, &parsed.font_size);
        } else if (strcmp(key, "font_family") == 0) {
            valid = strlen(value) < sizeof(parsed.font_family);
            if (valid) memcpy(parsed.font_family, value, strlen(value) + 1u);
        } else if (strcmp(key, "ligatures") == 0) {
            if (strcmp(value, "enabled") == 0) parsed.ligatures = true;
            else if (strcmp(value, "disabled") == 0) parsed.ligatures = false;
            else valid = false;
        } else if (strcmp(key, "foreground") == 0) {
            valid = parse_color(value, parsed.foreground);
        } else if (strcmp(key, "background") == 0) {
            valid = parse_color(value, parsed.background);
        } else if (strncmp(key, "color", 5) == 0) {
            unsigned index = 0;
            valid = parse_unsigned(key + 5, 0, 15, &index) &&
                    parse_color(value, parsed.palette[index]);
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
        } else if (strcmp(key, "bell") == 0) {
            if (strcmp(value, "visual") == 0) parsed.bell_mode = UI_BELL_VISUAL;
            else if (strcmp(value, "none") == 0) parsed.bell_mode = UI_BELL_NONE;
            else valid = false;
        } else if (strcmp(key, "osc52") == 0) {
            if (strcmp(value, "disabled") == 0) parsed.osc52_mode = UI_OSC52_DISABLED;
            else if (strcmp(value, "enabled") == 0) parsed.osc52_mode = UI_OSC52_ENABLED;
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
    const char *override_path = getenv("AEGIS_CONFIG");
    if (override_path != NULL && *override_path != '\0') {
        return ui_config_load_file(config, override_path);
    }
    const char *base = getenv("XDG_CONFIG_HOME");
    char path[1024];
    if (base != NULL && *base != '\0') {
        int length = snprintf(path, sizeof(path), "%s/aegis-term/config.ini", base);
        if (length <= 0 || (size_t)length >= sizeof(path)) return false;
    } else {
        const char *home = getenv("HOME");
        if (home == NULL || *home == '\0') return false;
        int length = snprintf(path, sizeof(path), "%s/.config/aegis-term/config.ini", home);
        if (length <= 0 || (size_t)length >= sizeof(path)) return false;
    }
    return ui_config_load_file(config, path);
}
