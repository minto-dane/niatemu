#include "platform/ui_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        return 1; \
    } \
} while (0)

int main(void)
{
    const char *valid_path = "/tmp/niatemu-ui-valid.ini";
    const char *invalid_path = "/tmp/niatemu-ui-invalid.ini";
    FILE *file = fopen(valid_path, "we");
    CHECK(file != NULL);
    fputs("font_size=17\nforeground=#112233\nbackground=#f0e0d0\ncolor1=#010203\nscrollback_lines=4321\nbell=none\nosc52=enabled\nkeybind=ctrl+alt+q=close_tab\n", file);
    CHECK(fclose(file) == 0);

    UiConfig config;
    ui_config_defaults(&config);
    CHECK(ui_config_load_file(&config, valid_path));
    CHECK(config.font_size == 17);
    CHECK(config.foreground[0] == 0x11 && config.foreground[1] == 0x22 && config.foreground[2] == 0x33);
    CHECK(config.background[0] == 0xf0 && config.background[1] == 0xe0 && config.background[2] == 0xd0);
    CHECK(config.palette[1][0] == 0x01 && config.palette[1][1] == 0x02 && config.palette[1][2] == 0x03);
    CHECK(config.scrollback_lines == 4321);
    CHECK(config.bell_mode == UI_BELL_NONE);
    CHECK(config.osc52_mode == UI_OSC52_ENABLED);
    /* merge semantics: the custom binding is added on top of the defaults,
       not a replacement of the whole table (the old wipe behavior made every
       default shortcut — and every menu entry dispatching through it — dead
       for any user with a single keybind= line) */
    CHECK(config.keybinding_count == 38); /* 37 defaults + 1 appended custom */
    CHECK(ui_config_action_for_key(&config, 'q', true, false, true) == UI_ACTION_CLOSE_TAB);
    CHECK(ui_config_action_for_key(&config, 'q', true, true, true) == UI_ACTION_NONE);
    CHECK(ui_config_action_for_key(&config, 'w', true, true, false) == UI_ACTION_CLOSE_TAB);
    CHECK(ui_config_action_for_key(&config, '=', true, true, false) == UI_ACTION_FONT_ZOOM_IN);

    file = fopen(invalid_path, "we");
    CHECK(file != NULL);
    fputs("font_size=999999999999999999999999\n", file);
    CHECK(fclose(file) == 0);
    ui_config_defaults(&config);
    CHECK(!ui_config_load_file(&config, invalid_path));
    CHECK(config.font_size == 14);
    CHECK(config.scrollback_lines == 1000);
    CHECK(config.osc52_mode == UI_OSC52_DISABLED);

    file = fopen(invalid_path, "we");
    CHECK(file != NULL);
    fputs("unknown_setting=1\n", file);
    CHECK(fclose(file) == 0);
    ui_config_defaults(&config);
    CHECK(!ui_config_load_file(&config, invalid_path));

    remove(valid_path);
    remove(invalid_path);
    puts("ui config behavior tests passed");
    return 0;
}
