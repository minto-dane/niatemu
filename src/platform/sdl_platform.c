#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#include "render/image_decode.h"
#include "core/input.h"
#include "core/term.h"
#ifdef NIATEMU_ISOLATED
#include "isolation/iso_term_shim.h"
#include "isolation/iso_protocol.h"
#endif
#include "core/unicode.h"
#include "platform/platform.h"
#include "platform/app_scope.h"
#include "platform/pty_posix.h"
#include "platform/pty_stream.h"
#include "platform/control_server.h"
#include "platform/x11_dock.h"
#include "platform/font_broker.h"
#include "platform/pty_hub.h"
#include "platform/drop_filter.h"
#include "platform/session_broker.h"
#include "platform/resource_policy.h"
#include "platform/split_layout.h"
#include "platform/sandbox.h"
#include "platform/image_child.h"
#include <signal.h>
#include "platform/ui_config.h"
#include "platform/ui_strings.h"
#include "platform/workspace.h"
#include "platform/url_broker.h"

#include "render/render.h"

#include <SDL3/SDL.h>
#include <fcft/fcft.h>

#include <dirent.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <errno.h>
#include <stdint.h>
#include <malloc.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <string.h>

#define INITIAL_COLUMNS 80u

static unsigned g_dim_alpha = 60;
static unsigned g_profile_index = 0;
static unsigned g_pad_x = 0;
static bool g_lazy_fonts;
static unsigned g_pad_y = 0;
static int g_tab_hover = -1;
static uint16_t cfg_initial_columns = INITIAL_COLUMNS;
static uint16_t cfg_initial_rows = 24u;
#define INITIAL_ROWS 24u
#ifdef NIATEMU_ISOLATED
#define MAX_COLUMNS ISO_LAYOUT_COLUMNS
#define MAX_ROWS (ISO_LAYOUT_ROWS + 2u) /* renderer includes two chrome rows */
#else
#define MAX_COLUMNS 2048u
#define MAX_ROWS 1024u
#endif

#define MAX_SELECTION_COPY_BYTES (1024u * 1024u)
/* Bulk output and animation coalesce at 60 Hz. A local edit or wheel
   event may bring the next frame forward, without a periodic idle timer. */
#define FRAME_INTERVAL_NS 16666667ull
#define INPUT_INTERVAL_NS 8333334ull

#define IME_MAX_CANDIDATES 12u
#define IME_CANDIDATE_CAPACITY 128u

typedef struct ImeState {
    bool active;
    char text[512];
    int32_t start;
    int32_t length;
    char candidates[IME_MAX_CANDIDATES][IME_CANDIDATE_CAPACITY];
    size_t candidate_count;
    int32_t selected_candidate;
} ImeState;

typedef struct SelectionState {
    bool active;
    bool dragging;
    uint32_t anchor_row;
    uint16_t anchor_column;
    uint32_t current_row;
    uint16_t current_column;
    bool rectangular;
    char *text;
} SelectionState;

typedef struct SearchState {
    bool active;
    char query[256];
    size_t query_length;
    bool match_valid;
    uint32_t match_line;
} SearchState;

#define URL_HINT_MAX 26u

typedef struct UrlHint {
    char label;
    uint16_t row;
    uint16_t column;
    char uri[512];
} UrlHint;

typedef struct UrlHintState {
    bool active;
    UrlHint entries[URL_HINT_MAX];
    unsigned count;
} UrlHintState;

typedef struct ViState {
    bool active;
    bool selecting;
    uint32_t row;
    uint16_t column;
} ViState;

typedef struct Presenter {
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_Texture *texture;
    bool use_window_surface;
    bool direct_surface;
    uint64_t zoom_expiry_ms;
    TermZoomCache zoom_cache;
    /* framebuffer page reclaimer: pages whose content has not been rewritten
       for a grace period are madvise(MADV_DONTNEED)-released after being
       pushed. the window content persists server-side; rewrite-on-demand
       repopulates pages automatically through zero-fill faults, which is
       exactly correct because rows restart from OP_SRC fills before any
       blending (see pixman_render.c). stamps are milliseconds, 0 means the
       page is already released. */
    uint32_t *fb_stamps;
    unsigned fb_pages;
    uint8_t *fb_base;
    size_t fb_size;
    uint32_t fb_last_scan;
} Presenter;

typedef struct HyperlinkPrompt {
    bool active;
    char uri[256];
} HyperlinkPrompt;

typedef struct CloseConfirm {
    bool active;
} CloseConfirm;

typedef struct EraseConfirm {
    bool active;
} EraseConfirm;

typedef struct PastePrompt {
    bool active;
    char *text;
    unsigned lines;
    unsigned hidden;
    size_t bytes;
} PastePrompt;
typedef struct Osc52Prompt {
    bool active;
    char *text;
    uint8_t targets;
} Osc52Prompt;

typedef struct UnicodeInputState {
    bool active;
    uint32_t value;
    unsigned digits;
} UnicodeInputState;

typedef struct TabRenameState {
    bool active;
    unsigned tab_index;
    char buffer[64];
    size_t length;
} TabRenameState;

typedef struct SessionUiState {
    bool attention;
    uint32_t pending_events;
    uint16_t scroll_offset;
    uint16_t previous_scrollback_count;
    uint32_t previous_scrollback_epoch;
    SelectionState selection;
    ImeState ime;
    SearchState search;
    ViState vi;
    bool ime_key_suppresses_text;
    unsigned bell_flash_frames;
    unsigned notification_frames;
    char notification[256];
    HyperlinkPrompt hyperlink_prompt;
    CloseConfirm close_confirm;
    EraseConfirm erase_confirm;
    PastePrompt paste_prompt;
    Osc52Prompt osc52_prompt;
    UrlHintState url_hints;
    UnicodeInputState unicode_input;
} SessionUiState;

#define PLATFORM_IMAGE_CACHE_SIZE 16u
#define PLATFORM_IMAGE_BUDGET ((size_t)IMAGE_DECODE_MAX_PIXELS * 4u)

typedef struct PlatformImage {
    const TermTerminal *owner;
    uint32_t id;
    uint8_t *rgba;
    int width;
    int height;
} PlatformImage;

static PlatformImage platform_images[PLATFORM_IMAGE_CACHE_SIZE];
static size_t image_count;
static size_t image_bytes;

static PlatformImage *platform_image_find(const TermTerminal *owner, uint32_t id)
{
    for (size_t index = 0; index < image_count; index++) {
        if (platform_images[index].owner == owner && platform_images[index].id == id) {
            return &platform_images[index];
        }
    }
    return NULL;
}

static void platform_image_drop(PlatformImage *image)
{
    image_bytes -= (size_t)image->width * (size_t)image->height * 4u;
    image_decode_free(image->rgba);
    size_t index = (size_t)(image - platform_images);
    image_count--;
    memmove(image, image + 1, (image_count - index) * sizeof(*image));
    platform_images[image_count] = (PlatformImage){0};
}

static void platform_image_release_session(const TermTerminal *owner)
{
    for (size_t i = image_count; i > 0; i--) {
        if (platform_images[i - 1].owner == owner) platform_image_drop(&platform_images[i - 1]);
    }
}

static bool platform_image_prune(const TermTerminal *owner)
{
    size_t before = image_count;
    for (size_t i = image_count; i > 0; i--) {
        PlatformImage *image = &platform_images[i - 1];
        if (image->owner == owner && !term_image_is_placed(owner, image->id))
            platform_image_drop(image);
    }
    return image_count != before;
}

static void platform_image_store(const TermTerminal *owner, uint32_t id, uint8_t *rgba, int width, int height)
{
    /* A slot count alone allowed sixteen maximum-sized images to remain
       resident. Evict in insertion order, including replacements with the
       same id. */
    size_t bytes = (size_t)width * (size_t)height * 4u;
    if (bytes > PLATFORM_IMAGE_BUDGET) {
        image_decode_free(rgba);
        return;
    }
    PlatformImage *old = platform_image_find(owner, id);
    if (old != NULL) platform_image_drop(old);
    while (image_count == PLATFORM_IMAGE_CACHE_SIZE || image_bytes > PLATFORM_IMAGE_BUDGET - bytes)
        platform_image_drop(&platform_images[0]);
    platform_images[image_count++] = (PlatformImage){owner, id, rgba, width, height};
    image_bytes += bytes;
}

static ImageDecoderChild *g_image_decoder = NULL;

static uint8_t *platform_decode_image_isolated(const uint8_t *png, size_t length, int *width, int *height)
{
    /* isolated child when available; direct decode only if the helper never
       started (degraded but functional — the sandbox still applies) */
    if (g_image_decoder != NULL && g_image_decoder->active) {
        return image_decoder_decode(g_image_decoder, png, length, width, height);
    }
    return image_decode_rgba(png, length, width, height);
}

static void platform_handle_image_event(TermTerminal *terminal, int cell_width, int cell_height)
{
    if (term_image_event_sixel(terminal)) {
        uint32_t image_id = term_image_event_id(terminal);
        int width = 0;
        int height = 0;
        uint8_t *rgba = term_sixel_take_rgba(terminal, &width, &height);
        if (rgba == NULL || width <= 0 || height <= 0 || width > IMAGE_DECODE_MAX_DIMENSION ||
            height > IMAGE_DECODE_MAX_DIMENSION ||
            (size_t)width * (size_t)height > IMAGE_DECODE_MAX_PIXELS) {
            free(rgba);
            return;
        }
        platform_image_store(terminal, image_id, rgba, width, height);
        if (cell_width > 0 && cell_height > 0) {
            unsigned rows_span = ((unsigned)height + (unsigned)cell_height - 1u) / (unsigned)cell_height;
            unsigned cols_span = ((unsigned)width + (unsigned)cell_width - 1u) / (unsigned)cell_width;
            if (rows_span > 512u) rows_span = 512u;
            if (cols_span > 512u) cols_span = 512u;
            (void)term_image_set_span(terminal, image_id, (uint16_t)rows_span, (uint16_t)cols_span);
        }
        return;
    }
    /* the core already bounds payloads at TERM_IMAGE_PAYLOAD_CAPACITY
       base64 bytes; the GUI must accept everything the core accepts or large
       images silently vanish */
    size_t payload_capacity = term_image_payload_length(terminal) + 1u;
    if (payload_capacity == 1u || payload_capacity > TERM_IMAGE_PAYLOAD_CAPACITY + 1u) return;
    char *payload = malloc(payload_capacity);
    if (payload == NULL) return;
    size_t payload_length = term_image_copy_payload(terminal, payload, payload_capacity);
    uint32_t image_id = term_image_event_id(terminal);
    bool direct = term_image_event_direct(terminal);
    uint8_t *png_buffer = NULL;
    size_t png_length = 0;
    if (payload_length != 0 && direct) {
        /* exact worst-case decoded size for this payload: 3 bytes per 4
           base64 characters — no fixed cap, no wasted memory */
        size_t decode_capacity = (payload_length / 4u + 1u) * 3u;
        png_buffer = malloc(decode_capacity);
        if (png_buffer != NULL) {
            png_length = image_base64_decode(payload, payload_length, png_buffer, decode_capacity);
        }
    } else if (payload_length != 0) {
        /* kitty file medium (t=f) is not honored: the path is attacker-controlled
         * when output comes from a remote host (ssh), and displaying the decoded
         * contents as an image is a local-file-read primitive. Direct inline
         * transfer is the only accepted medium, matching the threat model. */
    }
    free(payload);
    if (png_buffer == NULL || png_length == 0 || png_length > IMAGE_DECODE_MAX_INPUT) {
        free(png_buffer);
        return;
    }
    int width = 0;
    int height = 0;
    uint8_t *rgba = platform_decode_image_isolated(png_buffer, png_length, &width, &height);
    free(png_buffer);
    if (rgba == NULL) return;
    platform_image_store(terminal, image_id, rgba, width, height);
    if (cell_width > 0 && cell_height > 0) {
        unsigned rows_span = ((unsigned)height + (unsigned)cell_height - 1u) / (unsigned)cell_height;
        unsigned cols_span = ((unsigned)width + (unsigned)cell_width - 1u) / (unsigned)cell_width;
        if (rows_span > 512u) rows_span = 512u;
        if (cols_span > 512u) cols_span = 512u;
        (void)term_image_set_span(terminal, image_id, (uint16_t)rows_span, (uint16_t)cols_span);
    }
}

typedef struct TerminalSession {
    bool active;
    int tab_index;
    TermTerminal *terminal;
    PosixPty pty;
    int hub_slot;
    char fallback_working_directory[1024];
    SessionUiState ui;
} TerminalSession;

typedef struct TerminalTab {
    bool active;
    SplitLayout layout;
    /* user-assigned name overrides the escape-sequence title when non-empty */
    char custom_title[64];
} TerminalTab;


static bool platform_color_scheme_dark(const UiConfig *config);

static uint32_t normalized_binding_key(SDL_Keycode key)
{
    if (key == SDLK_INSERT) return 0x10000001u;
    if (key == SDLK_RIGHT) return 0x10000002u;
    if (key == SDLK_LEFT) return 0x10000003u;
    if (key == SDLK_PAGEUP) return 0x10000004u;
    if (key == SDLK_PAGEDOWN) return 0x10000005u;
    if (key == SDLK_F11) return 0x10000006u;
    if (key == SDLK_UP) return 0x10000007u;
    if (key == SDLK_DOWN) return 0x10000008u;
    return (uint32_t)key;
}

static int control_hex_value(uint8_t byte)
{
    if (byte >= '0' && byte <= '9') return byte - '0';
    if (byte >= 'a' && byte <= 'f') return byte - 'a' + 10;
    if (byte >= 'A' && byte <= 'F') return byte - 'A' + 10;
    return -1;
}

/* output flows through the hub's per-slot queue so that a child process which
   stops reading cannot freeze the UI: the hub thread writes whenever poll
   reports the master fd writable. the queue preserves per-session ordering
   since the UI thread is the only producer. before the hub exists or after
   teardown begins, writes fall back to the direct path — correct for the
   small responses involved in those windows */
static PtyHub *g_output_hub = NULL;

/* control server thread → SDL main loop wakeup: commands queued in the
   control pipe must be noticed immediately, not whenever the next x event
   happens to arrive. SDL_PushEvent is documented thread-safe */
static void control_wake_push_event(void *opaque)
{
    (void)opaque;
    static Uint32 user_event_type = 0;
    if (user_event_type == 0) {
        Uint32 registered = SDL_RegisterEvents(1);
        user_event_type = registered == (Uint32)-1 ? SDL_EVENT_USER : registered;
    }
    SDL_Event event;
    SDL_zero(event);
    event.type = user_event_type;
    (void)SDL_PushEvent(&event);
}

static void write_bytes(PosixPty *pty, const void *bytes, size_t length)
{
    if (pty->master >= 0 && length != 0) {
        PtyHub *hub = g_output_hub;
        if (hub != NULL && pty_hub_write_fd(hub, pty->master, bytes, length) == length) return;
        (void)posix_pty_write(pty, bytes, length);
    }
}


static bool keypad_key(uint32_t key, char *normal, char *application)
{
    struct KeypadMap { uint32_t key; char normal; char application; };
    static const struct KeypadMap map[] = {
        {SDLK_KP_0, '0', 'p'}, {SDLK_KP_1, '1', 'q'}, {SDLK_KP_2, '2', 'r'},
        {SDLK_KP_3, '3', 's'}, {SDLK_KP_4, '4', 't'}, {SDLK_KP_5, '5', 'u'},
        {SDLK_KP_6, '6', 'v'}, {SDLK_KP_7, '7', 'w'}, {SDLK_KP_8, '8', 'x'},
        {SDLK_KP_9, '9', 'y'}, {SDLK_KP_PERIOD, '.', 'n'}, {SDLK_KP_COMMA, ',', 'l'},
        {SDLK_KP_MINUS, '-', 'm'}, {SDLK_KP_PLUS, '+', 'k'}, {SDLK_KP_MULTIPLY, '*', 'j'},
        {SDLK_KP_DIVIDE, '/', 'o'}, {SDLK_KP_ENTER, '\r', 'M'},
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (map[i].key == key) {
            *normal = map[i].normal;
            *application = map[i].application;
            return true;
        }
    }
    return false;
}


static uint32_t keypad_keysym(uint32_t key)
{
    switch (key) {
    case SDLK_KP_ENTER: return 0xff8du;
    case SDLK_KP_MULTIPLY: return 0xffaau;
    case SDLK_KP_PLUS: return 0xffabu;
    case SDLK_KP_COMMA: return 0xffacu;
    case SDLK_KP_MINUS: return 0xffadu;
    case SDLK_KP_PERIOD: return 0xffaeu;
    case SDLK_KP_DIVIDE: return 0xffafu;
    case SDLK_KP_0: return 0xffb0u;
    case SDLK_KP_1: return 0xffb1u;
    case SDLK_KP_2: return 0xffb2u;
    case SDLK_KP_3: return 0xffb3u;
    case SDLK_KP_4: return 0xffb4u;
    case SDLK_KP_5: return 0xffb5u;
    case SDLK_KP_6: return 0xffb6u;
    case SDLK_KP_7: return 0xffb7u;
    case SDLK_KP_8: return 0xffb8u;
    case SDLK_KP_9: return 0xffb9u;
    default: return 0;
    }
}

static uint32_t special_key_keysym(uint32_t key)
{
    switch (key) {
    case SDLK_BACKSPACE: return 0xff08u;
    case SDLK_TAB: return 0xff09u;
    case SDLK_RETURN:
    case SDLK_RETURN2: return 0xff0du;
    case SDLK_ESCAPE: return 0xff1bu;
    case SDLK_DELETE: return 0xffffu;
    default: return 0;
    }
}

static uint32_t modifier_key_keysym(uint32_t key)
{
    switch (key) {
    case SDLK_LSHIFT: return 0xffe1u;
    case SDLK_RSHIFT: return 0xffe2u;
    case SDLK_LCTRL: return 0xffe3u;
    case SDLK_RCTRL: return 0xffe4u;
    case SDLK_LALT: return 0xffe9u;
    case SDLK_RALT: return 0xffeau;
    default: return 0;
    }
}

static bool write_extended_keysym(TermTerminal *terminal, PosixPty *pty, unsigned category,
                                  uint32_t keysym, uint8_t modifiers, bool *suppress_text_input)
{
    if (keysym == 0 || term_modify_key_mode(terminal, category) < 4) {
        return false;
    }
    modifiers = (uint8_t)(modifiers & ~(uint8_t)term_modify_key_ignore(terminal, category));
    uint8_t encoded[48];
    size_t length = term_encode_xterm_keysym(keysym, modifiers,
                                             term_format_key_mode(terminal, category) != 0,
                                             encoded, sizeof(encoded));
    if (length == 0) return false;
    write_bytes(pty, encoded, length);
    if (suppress_text_input != NULL) *suppress_text_input = true;
    return true;
}

static bool ordinary_key_scalar(const SDL_KeyboardEvent *key, uint32_t *scalar_out)
{
    if ((key->key & (SDLK_EXTENDED_MASK | SDLK_SCANCODE_MASK)) != 0) {
        return false;
    }
    uint32_t scalar = key->key;
    if (scalar != SDLK_TAB && scalar != SDLK_RETURN && scalar != SDLK_SPACE &&
        (scalar < 0x21u || scalar > 0x10ffffu)) {
        return false;
    }
    bool shift = (key->mod & SDL_KMOD_SHIFT) != 0;
    if (shift) {
        if (scalar >= 'a' && scalar <= 'z') {
            scalar = scalar - 'a' + 'A';
        } else {
            static const char plain[] = "1234567890-=[]\\;',./`";
            static const char shifted[] = "!@#$%^&*()_+{}|:\"<>?~";
            for (size_t i = 0; i < sizeof(plain) - 1u; i++) {
                if (scalar == (uint32_t)plain[i]) {
                    scalar = (uint32_t)shifted[i];
                    break;
                }
            }
        }
    }
    *scalar_out = scalar;
    return true;
}

static bool kitty_shifted_ascii(uint32_t scalar, uint32_t *shifted)
{
    if (scalar >= 'a' && scalar <= 'z') {
        *shifted = scalar - 'a' + 'A';
        return true;
    }
    static const char plain[] = "1234567890-=[]\\;',./`";
    static const char shifted_symbols[] = "!@#$%^&*()_+{}|:\"<>?~";
    for (size_t index = 0; index < sizeof(plain) - 1u; index++) {
        if (scalar == (uint32_t)plain[index]) {
            *shifted = (uint32_t)shifted_symbols[index];
            return true;
        }
    }
    return false;
}

static bool kitty_base_layout_ascii(SDL_Scancode scancode, uint32_t *base)
{
    if (scancode >= SDL_SCANCODE_A && scancode <= SDL_SCANCODE_Z) {
        *base = (uint32_t)('a' + (scancode - SDL_SCANCODE_A));
        return true;
    }
    if (scancode >= SDL_SCANCODE_1 && scancode <= SDL_SCANCODE_9) {
        *base = (uint32_t)('1' + (scancode - SDL_SCANCODE_1));
        return true;
    }
    if (scancode == SDL_SCANCODE_0) {
        *base = '0';
        return true;
    }
    return false;
}

typedef struct KittyFunctionalKey {
    SDL_Keycode key;
    uint32_t number;
    char final;
    bool keypad_text;
} KittyFunctionalKey;

static const KittyFunctionalKey kitty_functional_keys[] = {
    {SDLK_INSERT, 2, '~', false}, {SDLK_DELETE, 3, '~', false},
    {SDLK_LEFT, 1, 'D', false}, {SDLK_RIGHT, 1, 'C', false},
    {SDLK_UP, 1, 'A', false}, {SDLK_DOWN, 1, 'B', false},
    {SDLK_PAGEUP, 5, '~', false}, {SDLK_PAGEDOWN, 6, '~', false},
    {SDLK_HOME, 1, 'H', false}, {SDLK_END, 1, 'F', false},
    {SDLK_CAPSLOCK, 57358, 'u', false}, {SDLK_SCROLLLOCK, 57359, 'u', false},
    {SDLK_NUMLOCKCLEAR, 57360, 'u', false}, {SDLK_PRINTSCREEN, 57361, 'u', false},
    {SDLK_PAUSE, 57362, 'u', false}, {SDLK_MENU, 57363, 'u', false},
    {SDLK_F1, 1, 'P', false}, {SDLK_F2, 1, 'Q', false},
    {SDLK_F3, 13, '~', false}, {SDLK_F4, 1, 'S', false},
    {SDLK_F5, 15, '~', false}, {SDLK_F6, 17, '~', false},
    {SDLK_F7, 18, '~', false}, {SDLK_F8, 19, '~', false},
    {SDLK_F9, 20, '~', false}, {SDLK_F10, 21, '~', false},
    {SDLK_F11, 23, '~', false}, {SDLK_F12, 24, '~', false},
    {SDLK_F13, 57376, 'u', false}, {SDLK_F14, 57377, 'u', false},
    {SDLK_F15, 57378, 'u', false}, {SDLK_F16, 57379, 'u', false},
    {SDLK_F17, 57380, 'u', false}, {SDLK_F18, 57381, 'u', false},
    {SDLK_F19, 57382, 'u', false}, {SDLK_F20, 57383, 'u', false},
    {SDLK_F21, 57384, 'u', false}, {SDLK_F22, 57385, 'u', false},
    {SDLK_F23, 57386, 'u', false}, {SDLK_F24, 57387, 'u', false},
    {SDLK_KP_0, 57399, 'u', true}, {SDLK_KP_1, 57400, 'u', true},
    {SDLK_KP_2, 57401, 'u', true}, {SDLK_KP_3, 57402, 'u', true},
    {SDLK_KP_4, 57403, 'u', true}, {SDLK_KP_5, 57404, 'u', true},
    {SDLK_KP_6, 57405, 'u', true}, {SDLK_KP_7, 57406, 'u', true},
    {SDLK_KP_8, 57407, 'u', true}, {SDLK_KP_9, 57408, 'u', true},
    {SDLK_KP_PERIOD, 57409, 'u', true}, {SDLK_KP_DIVIDE, 57410, 'u', true},
    {SDLK_KP_MULTIPLY, 57411, 'u', true}, {SDLK_KP_MINUS, 57412, 'u', true},
    {SDLK_KP_PLUS, 57413, 'u', true}, {SDLK_KP_ENTER, 57414, 'u', false},
    {SDLK_KP_EQUALS, 57415, 'u', true}, {SDLK_KP_COMMA, 57416, 'u', true},
    {SDLK_MEDIA_PLAY, 57428, 'u', false}, {SDLK_MEDIA_PAUSE, 57429, 'u', false},
    {SDLK_MEDIA_PLAY_PAUSE, 57430, 'u', false}, {SDLK_MEDIA_STOP, 57432, 'u', false},
    {SDLK_MEDIA_FAST_FORWARD, 57433, 'u', false}, {SDLK_MEDIA_REWIND, 57434, 'u', false},
    {SDLK_MEDIA_NEXT_TRACK, 57435, 'u', false}, {SDLK_MEDIA_PREVIOUS_TRACK, 57436, 'u', false},
    {SDLK_MEDIA_RECORD, 57437, 'u', false}, {SDLK_VOLUMEDOWN, 57438, 'u', false},
    {SDLK_VOLUMEUP, 57439, 'u', false},
    {SDLK_LSHIFT, 57441, 'u', false}, {SDLK_LCTRL, 57442, 'u', false},
    {SDLK_LALT, 57443, 'u', false}, {SDLK_LGUI, 57444, 'u', false},
    {SDLK_RSHIFT, 57447, 'u', false}, {SDLK_RCTRL, 57448, 'u', false},
    {SDLK_RALT, 57449, 'u', false}, {SDLK_RGUI, 57450, 'u', false},
};

static const KittyFunctionalKey *kitty_functional_key(SDL_Keycode key)
{
    for (size_t index = 0; index < sizeof(kitty_functional_keys) / sizeof(kitty_functional_keys[0]); index++) {
        if (kitty_functional_keys[index].key == key) return &kitty_functional_keys[index];
    }
    return NULL;
}

static bool kitty_is_modifier_key(const KittyFunctionalKey *key)
{
    return key != NULL && key->final == 'u' && key->number >= 57441u && key->number <= 57454u;
}

static bool write_kitty_key(TermTerminal *terminal, PosixPty *pty, const SDL_KeyboardEvent *key,
                            bool *suppress_text_input)
{
    unsigned flags = term_kitty_keyboard_flags(terminal);
    if ((flags & (1u | 8u)) == 0) return false;
    bool ctrl = (key->mod & SDL_KMOD_CTRL) != 0;
    bool alt = (key->mod & SDL_KMOD_ALT) != 0;
    bool shift = (key->mod & SDL_KMOD_SHIFT) != 0;
    bool ordinary = (key->key & (SDLK_EXTENDED_MASK | SDLK_SCANCODE_MASK)) == 0 &&
                    key->key >= 0x20 && key->key <= 0x10ffff;
    bool encode = false;
    uint32_t scalar = 0;
    char final = 'u';
    const KittyFunctionalKey *functional = kitty_functional_key(key->key);
    bool legacy_c0 = key->key == SDLK_RETURN || key->key == SDLK_TAB || key->key == SDLK_BACKSPACE;
    if (ordinary) {
        scalar = (uint32_t)key->key;
        encode = (flags & 8u) != 0 || ((flags & 1u) != 0 && (ctrl || alt));
    } else if (key->key == SDLK_ESCAPE) {
        scalar = 27u;
        encode = (flags & (1u | 8u)) != 0;
    } else if (legacy_c0) {
        scalar = key->key == SDLK_RETURN ? 13u : key->key == SDLK_TAB ? 9u : 127u;
        encode = (flags & 8u) != 0;
    } else if (functional != NULL) {
        scalar = functional->number;
        final = functional->final;
        bool keypad_produces_text = functional->keypad_text && !ctrl && !alt;
        bool modifier_key = kitty_is_modifier_key(functional);
        encode = (flags & 8u) != 0 ||
                 ((flags & 1u) != 0 && !keypad_produces_text && !modifier_key);
    }
    if (!encode) return false;

    unsigned modifier = 1u + (shift ? 1u : 0u) + (alt ? 2u : 0u) + (ctrl ? 4u : 0u);
    unsigned event_type = key->type == SDL_EVENT_KEY_UP ? 3u : key->repeat ? 2u : 1u;
    bool report_event = (flags & 2u) != 0;
    char key_field[96];
    int key_length = snprintf(key_field, sizeof(key_field), "%u", scalar);
    if ((flags & 4u) != 0 && ordinary) {
        uint32_t shifted_key = 0;
        uint32_t base_key = 0;
        bool have_shifted = shift && kitty_shifted_ascii(scalar, &shifted_key);
        bool have_base = kitty_base_layout_ascii(key->scancode, &base_key) && base_key != scalar;
        if (have_shifted && have_base) {
            key_length = snprintf(key_field, sizeof(key_field), "%u:%u:%u", scalar, shifted_key, base_key);
        } else if (have_shifted) {
            key_length = snprintf(key_field, sizeof(key_field), "%u:%u", scalar, shifted_key);
        } else if (have_base) {
            key_length = snprintf(key_field, sizeof(key_field), "%u::%u", scalar, base_key);
        }
    }
    if (key_length <= 0 || (size_t)key_length >= sizeof(key_field)) return false;
    uint32_t text_scalar = 0;
    bool have_text = false;
    if ((flags & 16u) != 0 && event_type == 1u && ordinary && !ctrl && !alt && scalar <= 0x7eu) {
        if (shift && kitty_shifted_ascii(scalar, &text_scalar)) have_text = true;
        else if (!shift) {
            text_scalar = scalar;
            have_text = true;
        }
    }
    char sequence[128];
    int length;
    if (report_event) {
        if (have_text) length = snprintf(sequence, sizeof(sequence), "\x1b[%s;%u:%u;%u%c", key_field, modifier, event_type, text_scalar, final);
        else length = snprintf(sequence, sizeof(sequence), "\x1b[%s;%u:%u%c", key_field, modifier, event_type, final);
    } else if (have_text) {
        length = snprintf(sequence, sizeof(sequence), "\x1b[%s;%u;%u%c", key_field, modifier, text_scalar, final);
    } else if (modifier == 1u) {
        if (scalar == 1u && strchr("ABCDEFHPQS", final) != NULL) {
            length = snprintf(sequence, sizeof(sequence), "\x1b[%c", final);
        } else {
            length = snprintf(sequence, sizeof(sequence), "\x1b[%s%c", key_field, final);
        }
    } else {
        length = snprintf(sequence, sizeof(sequence), "\x1b[%s;%u%c", key_field, modifier, final);
    }
    if (length <= 0 || (size_t)length >= sizeof(sequence)) return false;
    write_bytes(pty, sequence, (size_t)length);
    if (suppress_text_input != NULL) *suppress_text_input = true;
    return true;
}

static bool write_key(TermTerminal *terminal, PosixPty *pty, const SDL_KeyboardEvent *key, bool *suppress_text_input)
{
    bool ctrl = (key->mod & SDL_KMOD_CTRL) != 0;
    bool alt = (key->mod & SDL_KMOD_ALT) != 0;
    bool shift = (key->mod & SDL_KMOD_SHIFT) != 0;

    uint8_t key_modifiers = 0;
    if (shift) key_modifiers |= TERM_KEYMOD_SHIFT;
    if (alt) key_modifiers |= TERM_KEYMOD_ALT;
    if (ctrl) key_modifiers |= TERM_KEYMOD_CTRL;

    if (write_kitty_key(terminal, pty, key, suppress_text_input)) {
        return true;
    }

    char keypad_normal = 0;
    char keypad_application = 0;
    bool is_keypad_key = keypad_key(key->key, &keypad_normal, &keypad_application);
    if (is_keypad_key && write_extended_keysym(terminal, pty, TERM_KEY_CATEGORY_KEYPAD,
                                               keypad_keysym(key->key), key_modifiers,
                                               suppress_text_input)) {
        return true;
    }
    if (write_extended_keysym(terminal, pty, TERM_KEY_CATEGORY_MODIFIER,
                              modifier_key_keysym(key->key), key_modifiers,
                              suppress_text_input) ||
        write_extended_keysym(terminal, pty, TERM_KEY_CATEGORY_SPECIAL,
                              special_key_keysym(key->key), key_modifiers,
                              suppress_text_input)) {
        return true;
    }
    if (!ctrl && !alt && !shift && is_keypad_key) {
        if ((term_modes(terminal) & TERM_MODE_APPLICATION_KEYPAD) != 0) {
            char sequence[3] = {0x1b, 'O', keypad_application};
            write_bytes(pty, sequence, sizeof(sequence));
        } else {
            write_bytes(pty, &keypad_normal, 1);
        }
        if (suppress_text_input != NULL) *suppress_text_input = true;
        return true;
    }

    uint32_t ordinary_scalar = 0;
    if (ordinary_key_scalar(key, &ordinary_scalar)) {
        uint8_t encoded[48];
        TermModifiedKeyOptions options = {
            .modify_other_keys = term_modify_other_keys(terminal),
            .ignore_modifiers = (uint8_t)term_modify_other_keys_ignore(terminal),
            .format_other_keys = term_format_other_keys(terminal) != 0,
        };
        size_t encoded_length = term_encode_modified_key_options(ordinary_scalar, key_modifiers,
                                                                 &options, encoded, sizeof(encoded));
        if (encoded_length != 0) {
            write_bytes(pty, encoded, encoded_length);
            if (suppress_text_input != NULL) *suppress_text_input = true;
            return true;
        }
    }

    if (ctrl && key->key >= SDLK_A && key->key <= SDLK_Z) {
        uint8_t value = (uint8_t)(key->key - SDLK_A + 1u);
        if (alt) write_bytes(pty, "\x1b", 1);
        write_bytes(pty, &value, 1);
        return true;
    }
    if (ctrl) {
        uint8_t value = 0;
        bool control = true;
        if (key->key == SDLK_LEFTBRACKET) value = 27;
        else if (key->key == SDLK_BACKSLASH) value = 28;
        else if (key->key == SDLK_RIGHTBRACKET) value = 29;
        else if (key->key == SDLK_CARET) value = 30;
        else if (key->key == SDLK_UNDERSCORE) value = 31;
        else if (key->key == SDLK_SPACE) value = 0;
        else control = false;
        if (control) {
            if (alt) write_bytes(pty, "\x1b", 1);
            write_bytes(pty, &value, 1);
            return true;
        }
    }

    if (alt && !ctrl && key->key >= 0x20 && key->key <= 0x7e) {
        uint8_t value = (uint8_t)key->key;
        if (shift && value >= 'a' && value <= 'z') value = (uint8_t)(value - 'a' + 'A');
        write_bytes(pty, "\x1b", 1);
        write_bytes(pty, &value, 1);
        return true;
    }

    TermKey mapped;
    switch (key->key) {
    case SDLK_RETURN:
    case SDLK_RETURN2: mapped = TERM_KEY_ENTER; break;
    case SDLK_BACKSPACE: mapped = TERM_KEY_BACKSPACE; break;
    case SDLK_TAB: mapped = TERM_KEY_TAB; break;
    case SDLK_ESCAPE: mapped = TERM_KEY_ESCAPE; break;
    case SDLK_UP: mapped = TERM_KEY_UP; break;
    case SDLK_DOWN: mapped = TERM_KEY_DOWN; break;
    case SDLK_RIGHT: mapped = TERM_KEY_RIGHT; break;
    case SDLK_LEFT: mapped = TERM_KEY_LEFT; break;
    case SDLK_HOME: mapped = TERM_KEY_HOME; break;
    case SDLK_END: mapped = TERM_KEY_END; break;
    case SDLK_PAGEUP: mapped = TERM_KEY_PAGEUP; break;
    case SDLK_PAGEDOWN: mapped = TERM_KEY_PAGEDOWN; break;
    case SDLK_DELETE: mapped = TERM_KEY_DELETE; break;
    case SDLK_INSERT: mapped = TERM_KEY_INSERT; break;
    case SDLK_F1: mapped = TERM_KEY_F1; break;
    case SDLK_F2: mapped = TERM_KEY_F2; break;
    case SDLK_F3: mapped = TERM_KEY_F3; break;
    case SDLK_F4: mapped = TERM_KEY_F4; break;
    case SDLK_F5: mapped = TERM_KEY_F5; break;
    case SDLK_F6: mapped = TERM_KEY_F6; break;
    case SDLK_F7: mapped = TERM_KEY_F7; break;
    case SDLK_F8: mapped = TERM_KEY_F8; break;
    case SDLK_F9: mapped = TERM_KEY_F9; break;
    case SDLK_F10: mapped = TERM_KEY_F10; break;
    case SDLK_F11: mapped = TERM_KEY_F11; break;
    case SDLK_F12: mapped = TERM_KEY_F12; break;
    default: return false;
    }

    uint8_t modifiers = 0;
    if (shift) modifiers |= TERM_KEYMOD_SHIFT;
    if (alt) modifiers |= TERM_KEYMOD_ALT;
    if (ctrl) modifiers |= TERM_KEYMOD_CTRL;
    uint8_t encoded[48];
    TermSpecialKeyOptions options = {
        .modify_cursor_keys = term_modify_key_mode(terminal, TERM_KEY_CATEGORY_CURSOR),
        .modify_function_keys = term_modify_key_mode(terminal, TERM_KEY_CATEGORY_FUNCTION),
        .ignore_cursor_modifiers = (uint8_t)term_modify_key_ignore(terminal, TERM_KEY_CATEGORY_CURSOR),
        .ignore_function_modifiers = (uint8_t)term_modify_key_ignore(terminal, TERM_KEY_CATEGORY_FUNCTION),
        .format_cursor_keys = term_format_key_mode(terminal, TERM_KEY_CATEGORY_CURSOR) != 0,
        .format_function_keys = term_format_key_mode(terminal, TERM_KEY_CATEGORY_FUNCTION) != 0,
        .backarrow_sends_backspace = (term_modes(terminal) & TERM_MODE_BACKARROW_SENDS_BACKSPACE) != 0,
        .automatic_newline = (term_modes(terminal) & TERM_MODE_AUTOMATIC_NEWLINE) != 0,
        .delete_sends_del = (term_modes(terminal) & TERM_MODE_DELETE_SENDS_DEL) != 0,
    };
    size_t length = term_encode_key_options(mapped, modifiers,
                                            (term_modes(terminal) & TERM_MODE_APPLICATION_CURSOR) != 0,
                                            &options, encoded, sizeof(encoded));
    write_bytes(pty, encoded, length);
    return true;
}

static uint32_t logical_row_for_view(const TermTerminal *terminal, uint16_t scroll_offset, uint16_t view_row)
{
    uint32_t scrollback = term_scrollback_count(terminal);
    uint32_t top = scrollback - scroll_offset;
    return top + view_row;
}

static const TermCell *logical_cell_public(const TermTerminal *terminal, uint32_t row, uint16_t column)
{
    uint32_t scrollback = term_scrollback_count(terminal);
    if (row < scrollback) return term_scrollback_cell_at(terminal, (uint16_t)row, column);
    uint32_t screen_row = row - scrollback;
    if (screen_row >= term_rows(terminal)) return NULL;
    return term_cell_at(terminal, (uint16_t)screen_row, column);
}

static bool selection_word_scalar(uint32_t scalar)
{
    return (scalar >= 'a' && scalar <= 'z') || (scalar >= 'A' && scalar <= 'Z') ||
           (scalar >= '0' && scalar <= '9') || scalar == '_' || scalar == '-' ||
           scalar == '.' || scalar == '/' || scalar == ':' || scalar == '@';
}

static void select_word_at(TerminalSession *session, SelectionState *selection,
                           uint32_t row, uint16_t column)
{
    TermTerminal *terminal = session->terminal;
    const TermCell *center = logical_cell_public(terminal, row, column);
    if (center == NULL || !selection_word_scalar(center->scalar)) return;
    uint16_t first = column;
    uint16_t last = column;
    while (first != 0) {
        const TermCell *cell = logical_cell_public(terminal, row, (uint16_t)(first - 1u));
        if (cell == NULL || !selection_word_scalar(cell->scalar)) break;
        first--;
    }
    while ((uint32_t)last + 1u < term_columns(terminal)) {
        const TermCell *cell = logical_cell_public(terminal, row, (uint16_t)(last + 1u));
        if (cell == NULL || !selection_word_scalar(cell->scalar)) break;
        last++;
    }
    selection->active = true;
    selection->dragging = false;
    selection->anchor_row = row;
    selection->anchor_column = first;
    selection->current_row = row;
    selection->current_column = last;
}

static bool adjust_selection_for_eviction(SelectionState *selection, uint32_t evictions)
{
    if (!selection->active) {
        return true;
    }
    if (selection->anchor_row < evictions || selection->current_row < evictions) {
        selection->active = false;
        selection->dragging = false;
        return false;
    }
    selection->anchor_row -= evictions;
    selection->current_row -= evictions;
    return true;
}

static unsigned mouse_reporting_modes(TermTerminal *terminal)
{
    TermMode modes = term_modes(terminal);
    return modes & (TERM_MODE_MOUSE_X10 | TERM_MODE_MOUSE_CLICK | TERM_MODE_MOUSE_DRAG | TERM_MODE_MOUSE_ANY);
}

static unsigned mouse_button_code(uint8_t button)
{
    if (button == SDL_BUTTON_LEFT) return 0;
    if (button == SDL_BUTTON_MIDDLE) return 1;
    if (button == SDL_BUTTON_RIGHT) return 2;
    if (button == SDL_BUTTON_X1) return 3;
    return 4;
}

static unsigned mouse_modifier_bits(void)
{
    SDL_Keymod mod = SDL_GetModState();
    unsigned bits = 0;
    if ((mod & SDL_KMOD_SHIFT) != 0) bits |= 4;
    if ((mod & SDL_KMOD_ALT) != 0) bits |= 8;
    if ((mod & SDL_KMOD_CTRL) != 0) bits |= 16;
    return bits;
}

static void report_mouse(TermTerminal *terminal, PosixPty *pty, unsigned code, float x, float y,
                         int cell_width, int cell_height, bool release)
{
    TermMode modes = term_modes(terminal);
    if (mouse_reporting_modes(terminal) == 0 || cell_width <= 0 || cell_height <= 0) {
        return;
    }
    if (release && (modes & TERM_MODE_MOUSE_X10) != 0) {
        return;
    }

    unsigned columns = (unsigned)term_columns(terminal);
    unsigned rows = (unsigned)term_rows(terminal);
    if (columns == 0 || rows == 0) {
        return;
    }
    /* pointer capture during tab drags delivers negative window-local
       coordinates at the edges. clamp in float before converting to an
       unsigned report position: casting a negative float to unsigned is
       undefined behavior and trips the runtime sanitizers in shipped
       builds, closing the window mid-drag. */
    float max_x = (float)columns * (float)cell_width;
    float max_y = (float)rows * (float)cell_height;
    if (!(x > 0.0f)) x = 0.0f;
    if (!(y > 0.0f)) y = 0.0f;
    if (x > max_x) x = max_x;
    if (y > max_y) y = max_y;

    unsigned column;
    unsigned row;
    if ((modes & TERM_MODE_MOUSE_PIXELS) != 0) {
        column = (unsigned)x + 1u;
        row = (unsigned)y + 1u;
        if (column > (unsigned)max_x) column = (unsigned)max_x;
        if (row > (unsigned)max_y) row = (unsigned)max_y;
    } else {
        column = (unsigned)(x / (float)cell_width) + 1u;
        row = (unsigned)(y / (float)cell_height) + 1u;
        if (column == 0) column = 1;
        if (row == 0) row = 1;
        if (column > columns) column = columns;
        if (row > rows) row = rows;
    }

    uint8_t encoded[32];
    size_t length = term_encode_mouse(modes, code, column, row, release, encoded, sizeof(encoded));
    write_bytes(pty, encoded, length);
}

static void paste_text(TermTerminal *terminal, PosixPty *pty, const char *text)
{
    if (text == NULL || text[0] == '\0') {
        return;
    }
    bool bracketed = (term_modes(terminal) & TERM_MODE_BRACKETED_PASTE) != 0;
    if (bracketed) {
        write_bytes(pty, "\x1b[200~", 6);
    }
    uint8_t filtered[512];
    size_t filtered_length = 0;
    for (const char *cursor = text; *cursor != '\0'; cursor++) {
        uint8_t byte = (uint8_t)*cursor;
        if (byte == 0x1b ||
            (byte < 0x20 && byte != '\t' && byte != '\r' && byte != '\n')) {
            continue;
        }
        /* strip invisible formatting characters that make pasted text display
           differently from what it is (trojan-source style spoofing): bidi
           controls U+202A-U+202E/U+2066-U+2069, zero-width U+200B-U+200F and
           the BOM/zero-width-no-break U+FEFF — all 3-byte UTF-8 sequences */
        if (byte == 0xe2 && cursor[1] != '\0' && cursor[2] != '\0') {
            uint8_t second = (uint8_t)cursor[1];
            uint8_t third = (uint8_t)cursor[2];
            bool bidi = (second == 0x80 && third >= 0xaa && third <= 0xae) ||
                        (second == 0x81 && third >= 0xa6 && third <= 0xa9);
            bool zero_width = second == 0x80 && third >= 0x8b && third <= 0x8f;
            if (bidi || zero_width) {
                cursor += 2;
                continue;
            }
        }
        if (byte == 0xef && (uint8_t)cursor[1] == 0xbb && (uint8_t)cursor[2] == 0xbf) {
            cursor += 2;
            continue;
        }
        filtered[filtered_length++] = byte;
        if (filtered_length == sizeof(filtered)) {
            write_bytes(pty, filtered, filtered_length);
            filtered_length = 0;
        }
    }
    write_bytes(pty, filtered, filtered_length);
    if (bracketed) {
        write_bytes(pty, "\x1b[201~", 6);
    }
}

static void paste_prompt_clear(PastePrompt *prompt)
{
    free(prompt->text);
    prompt->text = NULL;
    prompt->lines = 0;
    prompt->active = false;
}

static bool paste_text_is_multiline(const char *text)
{
    return text != NULL && (strchr(text, '\n') != NULL || strchr(text, '\r') != NULL);
}

static unsigned count_invisible_formatting(const char *text)
{
    unsigned count = 0;
    if (text == NULL) return 0;
    for (const char *cursor = text; *cursor != '\0'; cursor++) {
        uint8_t byte = (uint8_t)*cursor;
        if (byte == 0xe2 && cursor[1] != '\0' && cursor[2] != '\0') {
            uint8_t second = (uint8_t)cursor[1];
            uint8_t third = (uint8_t)cursor[2];
            if ((second == 0x80 && third >= 0xaa && third <= 0xae) ||
                (second == 0x81 && third >= 0xa6 && third <= 0xa9) ||
                (second == 0x80 && third >= 0x8b && third <= 0x8f)) count++;
        }
        if (byte == 0xef && (uint8_t)cursor[1] == 0xbb && (uint8_t)cursor[2] == 0xbf) count++;
    }
    return count;
}
/* pastes beyond this size get the same confirmation as multiline pastes:
   a single line can still carry a malicious payload and the volume itself
   is worth seeing before it enters the input stream */
#define PASTE_CONFIRM_BYTES (64u * 1024u)

static void paste_clipboard(TermTerminal *terminal, PosixPty *pty, PastePrompt *prompt, UiPasteMultilineMode mode)
{
    char *clipboard = SDL_GetClipboardText();
    size_t bytes = clipboard != NULL ? strlen(clipboard) : 0;
    bool confirm = bytes > PASTE_CONFIRM_BYTES ||
                   (mode == UI_PASTE_MULTILINE_CONFIRM && paste_text_is_multiline(clipboard));
    if (confirm) {
        if (bytes > 1024u * 1024u) {
            SDL_free(clipboard);
            return;
        }
        paste_prompt_clear(prompt);
        prompt->text = clipboard;
        prompt->bytes = bytes;
        prompt->hidden = count_invisible_formatting(clipboard);
        prompt->lines = 1;
        for (const char *cursor = clipboard; *cursor != '\0'; cursor++) {
            if (*cursor == '\n' || *cursor == '\r') prompt->lines++;
        }
        prompt->active = true;
        return;
    }
    paste_text(terminal, pty, clipboard);
    SDL_free(clipboard);
}

static void paste_primary_selection(TermTerminal *terminal, PosixPty *pty, PastePrompt *prompt, UiPasteMultilineMode mode)
{
    /* middle-click paste must obey the same multiline/size confirmation as
       clipboard paste — bypassing it was the audit's P-5. identical logic,
       different source */
    char *selection = SDL_GetPrimarySelectionText();
    size_t bytes = selection != NULL ? strlen(selection) : 0;
    bool confirm = bytes > PASTE_CONFIRM_BYTES ||
                   (mode == UI_PASTE_MULTILINE_CONFIRM && paste_text_is_multiline(selection));
    if (confirm) {
        if (bytes > 1024u * 1024u) {
            SDL_free(selection);
            return;
        }
        paste_prompt_clear(prompt);
        prompt->text = selection;
        prompt->bytes = bytes;
        prompt->hidden = count_invisible_formatting(selection);
        prompt->lines = 1;
        for (const char *cursor = selection; *cursor != '\0'; cursor++) {
            if (*cursor == '\n' || *cursor == '\r') prompt->lines++;
        }
        prompt->active = true;
        return;
    }
    paste_text(terminal, pty, selection);
    SDL_free(selection);
}

static bool write_export_bytes(int fd, const uint8_t *bytes, size_t length)
{
    while (length != 0) {
        ssize_t written = write(fd, bytes, length);
        if (written < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        bytes += (size_t)written;
        length -= (size_t)written;
    }
    return true;
}

static bool export_scrollback_lines(TermTerminal *terminal, int fd)
{
    if (fd < 0) return false;
    if (lseek(fd, 0, SEEK_SET) < 0 || ftruncate(fd, 0) != 0) return false;
    enum { LINE_CAPACITY = 160 * 16 * 4 + 2 };
    uint8_t line[LINE_CAPACITY];
    uint32_t rows = term_scrollback_count(terminal) + term_rows(terminal);
    for (uint32_t row = 0; row < rows; row++) {
        size_t length = term_line_copy_text(terminal, row, line, LINE_CAPACITY - 1u);
        if (!write_export_bytes(fd, line, length)) return false;
        if (!term_logical_row_wrapped(terminal, row) && !write_export_bytes(fd, (const uint8_t *)"\n", 1)) return false;
    }
    return true;
}

static void forward_terminal_responses(TermTerminal *terminal, PosixPty *pty)
{
    uint8_t output[512];
    size_t length;
    while ((length = term_take_output(terminal, output, sizeof(output))) != 0) {
        write_bytes(pty, output, length);
    }
}

static void export_scrollback_history(TermTerminal *terminal, FILE *history_file,
                                      uint32_t pushes, uint32_t scrollback_count)
{
    if (history_file == NULL || pushes == 0 || scrollback_count == 0) return;
    /* All windows may share a history file. Reserve space for complete
       physical rows under a nonblocking lock, never truncating user data. */
    const off_t limit = 64 * 1024 * 1024;
    int fd = fileno(history_file);
    struct flock lock = {.l_type = F_WRLCK, .l_whence = SEEK_SET};
    if (fcntl(fd, F_SETLK, &lock) < 0) return;
    struct stat st;
    size_t remaining = 0;
    if (fstat(fd, &st) == 0 && st.st_size >= 0 && st.st_size < limit)
        remaining = (size_t)(limit - st.st_size);
    uint32_t exported = pushes < scrollback_count ? pushes : scrollback_count;
    uint32_t first = scrollback_count - exported;
    char line[32768];
    for (uint32_t row = first; remaining != 0 && row < scrollback_count; row++) {
        size_t length = term_logical_copy_text(terminal, row, 0, row,
                                               (uint16_t)(term_columns(terminal) - 1u),
                                               (uint8_t *)line, sizeof(line) - 1u);
        if (length >= sizeof(line)) length = sizeof(line) - 1u;
        if (!term_logical_row_wrapped(terminal, row)) line[length++] = '\n';
        if (length > remaining || fwrite(line, 1, length, history_file) != length) break;
        remaining -= length;
    }
    (void)fflush(history_file);
    lock.l_type = F_UNLCK;
    (void)fcntl(fd, F_SETLK, &lock);
}

static int tab_active_pane(const TerminalTab tabs[PTY_HUB_MAX_SESSIONS],
                           const TerminalSession sessions[PTY_HUB_MAX_SESSIONS], unsigned tab_index)
{
    if (tab_index >= PTY_HUB_MAX_SESSIONS || !tabs[tab_index].active) return -1;
    int node = tabs[tab_index].layout.active_node;
    if (!split_layout_leaf_valid(&tabs[tab_index].layout, node)) return -1;
    int pane = tabs[tab_index].layout.nodes[node].pane;
    return pane >= 0 && (unsigned)pane < PTY_HUB_MAX_SESSIONS && sessions[pane].active ? pane : -1;
}

static unsigned active_tab_index(const TerminalSession sessions[PTY_HUB_MAX_SESSIONS], unsigned active_index)
{
    int tab = sessions[active_index].tab_index;
    return tab >= 0 && (unsigned)tab < PTY_HUB_MAX_SESSIONS ? (unsigned)tab : 0;
}

static int find_tab_pane_at_cell(const TerminalTab *tab, uint16_t cell_column, uint16_t cell_row,
                                 uint16_t columns, uint16_t rows, SplitLayoutRect *out)
{
    SplitLayoutRect rects[SPLIT_LAYOUT_MAX_PANES];
    unsigned count = split_layout_rects(&tab->layout, columns, rows, rects, SPLIT_LAYOUT_MAX_PANES);
    for (unsigned index = 0; index < count; index++) {
        if (cell_column >= rects[index].column && cell_column < rects[index].column + rects[index].columns &&
            cell_row >= rects[index].row && cell_row < rects[index].row + rects[index].rows) {
            *out = rects[index];
            return rects[index].pane;
        }
    }
    return -1;
}

static bool active_pane_rect(const TerminalTab tabs[PTY_HUB_MAX_SESSIONS],
                             const TerminalSession sessions[PTY_HUB_MAX_SESSIONS], unsigned active_index,
                             uint16_t columns, uint16_t rows, SplitLayoutRect *out)
{
    unsigned tab_index = active_tab_index(sessions, active_index);
    SplitLayoutRect rects[SPLIT_LAYOUT_MAX_PANES];
    unsigned count = split_layout_rects(&tabs[tab_index].layout, columns, rows, rects, SPLIT_LAYOUT_MAX_PANES);
    for (unsigned index = 0; index < count; index++) {
        if (rects[index].pane == (int)active_index) {
            *out = rects[index];
            return true;
        }
    }
    return false;
}

static void reindex_tab_sessions(TerminalTab tabs[PTY_HUB_MAX_SESSIONS],
                                 TerminalSession sessions[PTY_HUB_MAX_SESSIONS])
{
    for (unsigned tab = 0; tab < PTY_HUB_MAX_SESSIONS; tab++) {
        if (!tabs[tab].active) continue;
        for (unsigned node = 0; node < SPLIT_LAYOUT_MAX_NODES; node++) {
            if (!tabs[tab].layout.nodes[node].active) continue;
            int pane = tabs[tab].layout.nodes[node].pane;
            if (pane >= 0 && (unsigned)pane < PTY_HUB_MAX_SESSIONS && sessions[pane].active) {
                sessions[pane].tab_index = (int)tab;
            }
        }
    }
}

static void sync_tab_layout(TerminalTab tabs[PTY_HUB_MAX_SESSIONS], unsigned tab_index,
                            TerminalSession sessions[PTY_HUB_MAX_SESSIONS],
                            uint16_t columns, uint16_t rows)
{
    if (tab_index >= PTY_HUB_MAX_SESSIONS || !tabs[tab_index].active) return;
    SplitLayoutRect rects[SPLIT_LAYOUT_MAX_PANES];
    unsigned count = split_layout_rects(&tabs[tab_index].layout, columns, rows, rects, SPLIT_LAYOUT_MAX_PANES);
    for (unsigned index = 0; index < count; index++) {
        int pane = rects[index].pane;
        if (pane < 0 || (unsigned)pane >= PTY_HUB_MAX_SESSIONS || !sessions[pane].active) continue;
        if (rects[index].columns == 0 || rects[index].rows == 0) continue;
        if (term_columns(sessions[pane].terminal) != rects[index].columns ||
            term_rows(sessions[pane].terminal) != rects[index].rows) {
            if (term_resize(sessions[pane].terminal, rects[index].columns, rects[index].rows)) {
                posix_pty_resize(&sessions[pane].pty, rects[index].columns, rects[index].rows);
            }
        }
    }
}

static void sync_all_tab_layouts(TerminalTab tabs[PTY_HUB_MAX_SESSIONS],
                                 TerminalSession sessions[PTY_HUB_MAX_SESSIONS],
                                 uint16_t columns, uint16_t rows)
{
    for (unsigned tab = 0; tab < PTY_HUB_MAX_SESSIONS; tab++) {
        if (tabs[tab].active) sync_tab_layout(tabs, tab, sessions, columns, rows);
    }
}

static void read_hub_stream(TerminalSession *session, PtyHub *hub)
{
    if (!session->active || session->hub_slot < 0) return;
    uint8_t input[8192];
    size_t length;
    while ((length = pty_hub_read(hub, (unsigned)session->hub_slot, input, sizeof(input))) != 0) {
#ifdef NIATEMU_ISOLATED
        /* in the isolated build the hub bytes are pure wakeup hints — the
           parser owns the terminal state machine, so there is nothing to
           feed. forwarding them would replay noise into the parser and
           retrigger wakeups: an infinite feedback loop that also corrupts
           terminal state */
        (void)input;
        (void)length;
        break;
#else
        term_write(session->terminal, input, length);
        forward_terminal_responses(session->terminal, &session->pty);
#endif
    }
}

static const char NIATEMU_BASH_INTEGRATION[] =
    "# niatemu shell integration (OSC 133 semantic prompts)\n"
    "if [ -f /etc/bash.bashrc ]; then . /etc/bash.bashrc; fi\n"
    "if [ -f /etc/bashrc ]; then . /etc/bashrc; fi\n"
    "if [ -f ~/.bashrc ]; then . ~/.bashrc; fi\n"
    "__niatemu_pc() {\n"
    "    local st=$?\n"
    "    printf '\\033]133;D;%s\\033\\\\' \"$st\"\n"
    "    printf '\\033]133;A\\033\\\\'\n"
    "}\n"
    "case \";$PROMPT_COMMAND\" in\n"
    "    *__niatemu_pc*) ;;\n"
    "    *) PROMPT_COMMAND=\"__niatemu_pc${PROMPT_COMMAND:+;$PROMPT_COMMAND}\" ;;\n"
    "esac\n"
    "PS0='\\033]133;C\\033\\\\'\n"
    "PS1=\"${PS1}\"'\\[\\033]133;B\\033\\\\\\]'\n";

typedef enum SettingsEntryKind {
    SETTINGS_BOOL,
    SETTINGS_CYCLE,
} SettingsEntryKind;

typedef enum SettingsEntryId {
    SETTINGS_LIGATURES = 0,
    SETTINGS_SHELL_INTEGRATION,
    SETTINGS_COPY_ON_SELECT,
    SETTINGS_THEME,
    SETTINGS_BELL,
    SETTINGS_OSC52,
    SETTINGS_CONTRAST,
    SETTINGS_FONT_SIZE,
    SETTINGS_PADDING,
    SETTINGS_DIM,
    SETTINGS_COUNT
} SettingsEntryId;

typedef struct SettingsOverlay {
    bool active;
    unsigned selected;
    int expanded; /* entry index whose choice list is open, or -1 */
    unsigned expanded_hover;
} SettingsOverlay;

static const char *const SETTINGS_LABELS[SETTINGS_COUNT] = {
    "ligatures",
    "shell integration",
    "copy on select",
    "theme",
    "bell mode",
    "osc52 clipboard",
    "minimum contrast",
    "font size",
    "window padding",
    "inactive pane dim",
};

static void settings_format_value(const UiConfig *config, unsigned entry, char *output, size_t capacity)
{
    switch ((SettingsEntryId)entry) {
    case SETTINGS_LIGATURES:
        snprintf(output, capacity, "%s", config->ligatures ? "enabled" : "disabled");
        break;
    case SETTINGS_SHELL_INTEGRATION:
        snprintf(output, capacity, "%s", config->shell_integration ? "enabled" : "disabled");
        break;
    case SETTINGS_COPY_ON_SELECT:
        snprintf(output, capacity, "%s", config->copy_on_select ? "enabled" : "disabled");
        break;
    case SETTINGS_THEME: {
        /* report the first preset matching current colors, else custom */
        const char *match = "custom";
        for (size_t ti = 0; ti < UI_THEMES_COUNT; ti++) {
            if (memcmp(config->background, UI_THEMES[ti].background, 3) == 0 &&
                memcmp(config->foreground, UI_THEMES[ti].foreground, 3) == 0) {
                match = UI_THEMES[ti].name;
                break;
            }
        }
        snprintf(output, capacity, "%s", match);
        break;
    }
    case SETTINGS_BELL:
        snprintf(output, capacity, "%s", config->bell_mode == UI_BELL_VISUAL ? "visual" : "none");
        break;
    case SETTINGS_OSC52:
        snprintf(output, capacity, "%s", config->osc52_mode == UI_OSC52_ENABLED ? "enabled" :
                                         config->osc52_mode == UI_OSC52_CONFIRM ? "confirm" : "disabled");
        break;
    case SETTINGS_CONTRAST:
        snprintf(output, capacity, "%.1f", (double)config->minimum_contrast_x10 / 10.0);
        break;
    case SETTINGS_FONT_SIZE:
        snprintf(output, capacity, "%u", config->font_size);
        break;
    case SETTINGS_PADDING:
        snprintf(output, capacity, "%ux%u", config->window_padding_x, config->window_padding_y);
        break;
    case SETTINGS_DIM:
        snprintf(output, capacity, "%u", config->inactive_dim_alpha);
        break;
    default:
        output[0] = '\0';
        break;
    }
}

/* Enumerated-choice model for expandable entries (Haiku-style popup lists):
   entries with a finite small choice set expand in place; numeric entries
   return 0 choices and stay cycle-based. */
static unsigned settings_entry_choice_count(unsigned entry)
{
    switch ((SettingsEntryId)entry) {
    case SETTINGS_LIGATURES:
    case SETTINGS_SHELL_INTEGRATION:
    case SETTINGS_COPY_ON_SELECT:
    case SETTINGS_BELL:
        return 2u;
    case SETTINGS_OSC52:
        return 3u;
    case SETTINGS_THEME:
        return (unsigned)UI_THEMES_COUNT;
    case SETTINGS_CONTRAST:
        return 4u;
    default:
        return 0u;
    }
}

static void settings_entry_choice_label(unsigned entry, unsigned choice, char *output, size_t capacity)
{
    switch ((SettingsEntryId)entry) {
    case SETTINGS_LIGATURES:
    case SETTINGS_SHELL_INTEGRATION:
    case SETTINGS_COPY_ON_SELECT:
    case SETTINGS_OSC52:
        snprintf(output, capacity, "%s", choice == 2 ? "confirm" : choice == 1 ? "enabled" : "disabled");
        break;
    case SETTINGS_BELL:
        snprintf(output, capacity, "%s", choice == 0 ? "none" : "visual");
        break;
    case SETTINGS_THEME:
        snprintf(output, capacity, "%s", choice < UI_THEMES_COUNT ? UI_THEMES[choice].name : "?");
        break;
    case SETTINGS_CONTRAST: {
        static const char *const labels[] = {"1.0", "2.1", "4.5", "7.0"};
        snprintf(output, capacity, "%s", choice < 4u ? labels[choice] : "?");
        break;
    }
    default:
        output[0] = '\0';
        break;
    }
}

/* returns true when the renderer must be recreated */
static bool settings_apply_choice(UiConfig *config, unsigned entry, unsigned choice)
{
    switch ((SettingsEntryId)entry) {
    case SETTINGS_LIGATURES:
        config->ligatures = choice != 0;
        return true;
    case SETTINGS_SHELL_INTEGRATION:
        config->shell_integration = choice != 0;
        return false;
    case SETTINGS_COPY_ON_SELECT:
        config->copy_on_select = choice != 0;
        return false;
    case SETTINGS_BELL:
        config->bell_mode = choice != 0 ? UI_BELL_VISUAL : UI_BELL_NONE;
        return false;
    case SETTINGS_OSC52:
        config->osc52_mode = choice == 2 ? UI_OSC52_CONFIRM : choice == 1 ? UI_OSC52_ENABLED : UI_OSC52_DISABLED;
        return false;
    case SETTINGS_THEME:
        if (choice < UI_THEMES_COUNT) ui_config_apply_theme(config, UI_THEMES[choice].name);
        return true;
    case SETTINGS_CONTRAST: {
        static const unsigned steps[] = {10u, 21u, 45u, 70u};
        if (choice < 4u) config->minimum_contrast_x10 = steps[choice];
        return true;
    }
    default:
        return false;
    }
}

/* which choice index currently matches the config (for highlight) */
static int settings_entry_current_choice(const UiConfig *config, unsigned entry)
{
    switch ((SettingsEntryId)entry) {
    case SETTINGS_LIGATURES: return config->ligatures ? 1 : 0;
    case SETTINGS_SHELL_INTEGRATION: return config->shell_integration ? 1 : 0;
    case SETTINGS_COPY_ON_SELECT: return config->copy_on_select ? 1 : 0;
    case SETTINGS_BELL: return config->bell_mode == UI_BELL_VISUAL ? 1 : 0;
    case SETTINGS_OSC52: return config->osc52_mode == UI_OSC52_CONFIRM ? 2 : config->osc52_mode == UI_OSC52_ENABLED ? 1 : 0;
    case SETTINGS_CONTRAST: {
        static const unsigned steps[] = {10u, 21u, 45u, 70u};
        for (unsigned i = 0; i < 4u; i++) if (config->minimum_contrast_x10 == steps[i]) return (int)i;
        return -1;
    }
    case SETTINGS_THEME:
        for (size_t ti = 0; ti < UI_THEMES_COUNT; ti++) {
            if (memcmp(config->background, UI_THEMES[ti].background, 3) == 0 &&
                memcmp(config->foreground, UI_THEMES[ti].foreground, 3) == 0) return (int)ti;
        }
        return -1;
    default:
        return -1;
    }
}

/* theme-adaptive panel colors: the settings/menu surfaces derive from the
   active theme instead of fixed dark greys, so light themes get light
   panels and dark themes get dark panels with matching contrast */
/* single source of truth for the expanded-choice popup geometry: the list
   opens BESIDE the settings panel (right when it fits, left otherwise) rather
   than covering the rows underneath — the haiku-style behavior. render,
   click hit-testing and hover tracking must all use this or they drift */
static void settings_popup_geometry(int renderer_w, int renderer_h,
                                    int menu_x, int menu_y, int menu_width, int header_height,
                                    int row_height, int total_height, int expanded, unsigned choice_count,
                                    int *out_x, int *out_y, int *out_w, int *out_h)
{
    (void)total_height;
    int list_row_h = 24;
    int list_w = 200;
    int list_h = (int)choice_count * list_row_h + 8;
    int anchor_y = menu_y + header_height + expanded * row_height;
    int list_x = menu_x + menu_width + 6;
    if (list_x + list_w > renderer_w - 4) {
        list_x = menu_x - list_w - 6;
        if (list_x < 4) {
            /* narrow window fallback: overlap inside as before */
            list_x = menu_x + menu_width - list_w - 24;
        }
    }
    int list_y = anchor_y;
    if (list_y + list_h > renderer_h - 4) list_y = renderer_h - 4 - list_h;
    if (list_y < 4) list_y = 4;
    *out_x = list_x;
    *out_y = list_y;
    *out_w = list_w;
    *out_h = list_h;
}

static void ui_themed_panel_colors(const UiConfig *config,
                                   uint8_t *pr, uint8_t *pg, uint8_t *pb,
                                   uint8_t *tr, uint8_t *tg, uint8_t *tb)
{
    unsigned lum = (unsigned)config->background[0] * 299u +
                   (unsigned)config->background[1] * 587u +
                   (unsigned)config->background[2] * 114u;
    bool light_theme = lum > 128000u;
    for (int c = 0; c < 3; c++) {
        int base = config->background[c];
        int adjusted = light_theme ? base - 14 : base + 14;
        if (adjusted < 0) adjusted = 0;
        if (adjusted > 255) adjusted = 255;
        uint8_t v = (uint8_t)adjusted;
        if (c == 0) *pr = v;
        else if (c == 1) *pg = v;
        else *pb = v;
        int t = config->foreground[c];
        if (c == 0) *tr = (uint8_t)t;
        else if (c == 1) *tg = (uint8_t)t;
        else *tb = (uint8_t)t;
    }
}

/* Cycle or toggle the setting forward/backward. Returns true when the renderer
   must be recreated for the change to take effect. */
static bool settings_cycle_entry(UiConfig *config, unsigned entry, bool forward)
{
    bool needs_renderer = false;
    switch ((SettingsEntryId)entry) {
    case SETTINGS_LIGATURES:
        config->ligatures = !config->ligatures;
        needs_renderer = true;
        break;
    case SETTINGS_SHELL_INTEGRATION:
        config->shell_integration = !config->shell_integration;
        break;
    case SETTINGS_COPY_ON_SELECT:
        config->copy_on_select = !config->copy_on_select;
        break;
    case SETTINGS_THEME: {
        size_t count = UI_THEMES_COUNT;
        size_t current = 0;
        bool found = false;
        for (size_t ti = 0; ti < count; ti++) {
            if (memcmp(config->background, UI_THEMES[ti].background, 3) == 0 &&
                memcmp(config->foreground, UI_THEMES[ti].foreground, 3) == 0) {
                current = ti;
                found = true;
                break;
            }
        }
        size_t next = !found ? 0 : (forward ? (current + 1) % count : (current + count - 1) % count);
        ui_config_apply_theme(config, UI_THEMES[next].name);
        needs_renderer = true;
        break;
    }
    case SETTINGS_BELL:
        config->bell_mode = config->bell_mode == UI_BELL_VISUAL ? UI_BELL_NONE : UI_BELL_VISUAL;
        break;
    case SETTINGS_OSC52:
        config->osc52_mode = config->osc52_mode == UI_OSC52_DISABLED ? UI_OSC52_ENABLED :
                             config->osc52_mode == UI_OSC52_ENABLED ? UI_OSC52_CONFIRM : UI_OSC52_DISABLED;
        break;
    case SETTINGS_CONTRAST: {
        static const unsigned steps[] = {10u, 21u, 45u, 70u};
        unsigned current = config->minimum_contrast_x10;
        int index = 0;
        for (int si = 0; si < 4; si++) {
            if (steps[si] == current) index = si;
        }
        index = forward ? (index + 1) % 4 : (index + 3) % 4;
        config->minimum_contrast_x10 = steps[index];
        needs_renderer = true;
        break;
    }
    case SETTINGS_FONT_SIZE: {
        int size = (int)config->font_size + (forward ? 1 : -1);
        if (size < 6) size = 6;
        if (size > 48) size = 48;
        config->font_size = (unsigned)size;
        needs_renderer = true;
        break;
    }
    case SETTINGS_PADDING: {
        static const unsigned steps[] = {0u, 4u, 8u, 16u, 24u};
        unsigned current = config->window_padding_x;
        int index = 0;
        for (int si = 0; si < 5; si++) {
            if (steps[si] == current) index = si;
        }
        index = forward ? (index + 1) % 5 : (index + 4) % 5;
        config->window_padding_x = steps[index];
        config->window_padding_y = steps[index];
        needs_renderer = true;
        break;
    }
    case SETTINGS_DIM: {
        int dim = (int)config->inactive_dim_alpha + (forward ? 20 : -20);
        if (dim < 0) dim = 200;
        if (dim > 200) dim = 0;
        config->inactive_dim_alpha = (unsigned)dim;
        g_dim_alpha = (unsigned)dim;
        break;
    }
    default:
        break;
    }
    return needs_renderer;
}

typedef struct {
    const char *label;
    UiAction action;
} ContextMenuItem;

typedef struct {
    bool active;
    float x;
    float y;
    int hover;
    unsigned scroll;
} ContextMenu;

typedef struct HamburgerItem {
    const char *label;
    UiAction action;
} HamburgerItem;

typedef struct HamburgerMenu {
    bool active;
    int hover;
    unsigned scroll;
} HamburgerMenu;

/* Clean sectioned layout: NULL label renders as a thin separator line. */
static const HamburgerItem HAMBURGER_ITEMS[] = {
    { "New Tab", UI_ACTION_NEW_TAB },
    { "New Window", UI_ACTION_NEW_WINDOW },
    { "Move Tab to New Window", UI_ACTION_TAB_DETACH },
    { "Move Tab to Other Window", UI_ACTION_TAB_MERGE },
    { "Close Tab", UI_ACTION_CLOSE_TAB },
    { "Rename Tab", UI_ACTION_TAB_RENAME },
    { "Reopen Closed Tab", UI_ACTION_TAB_REOPEN },
    { NULL, UI_ACTION_NONE },
    { "Split Right", UI_ACTION_SPLIT_RIGHT },
    { "Split Down", UI_ACTION_SPLIT_DOWN },
    { "Zoom Pane", UI_ACTION_ZOOM_TOGGLE },
    { NULL, UI_ACTION_NONE },
    { "Copy", UI_ACTION_COPY },
    { "Paste", UI_ACTION_PASTE },
    { "Copy Last Command Output", UI_ACTION_COPY_LAST_COMMAND_OUTPUT },
    { "Search", UI_ACTION_SEARCH_TOGGLE },
    { NULL, UI_ACTION_NONE },
    { "Font Zoom In", UI_ACTION_FONT_ZOOM_IN },
    { "Font Zoom Out", UI_ACTION_FONT_ZOOM_OUT },
    { "Font Zoom Reset", UI_ACTION_FONT_ZOOM_RESET },
    { NULL, UI_ACTION_NONE },
    { "Settings", UI_ACTION_SETTINGS_TOGGLE },
    { NULL, UI_ACTION_NONE },
    { "View Crash Log", UI_ACTION_CRASH_LOG_VIEW },
    { "Erase All Data", UI_ACTION_ERASE_ALL_DATA },
};

#define HAMBURGER_COUNT (sizeof(HAMBURGER_ITEMS) / sizeof(HAMBURGER_ITEMS[0]))
#define HAMBURGER_BUTTON_CELLS 4u
#define PLUS_BUTTON_CELLS 3u
/* client-side window controls: minimize/maximize/close drawn at the right
   end of the strip, right of the hamburger. native titlebar buttons feel
   laggy and visually foreign; these respond on mouse-down like every other
   strip control */
#define WINBTN_CELLS 3u
#define WINBTN_COUNT 3u
#define WINBTN_MIN 0u
#define WINBTN_MAX 1u
#define WINBTN_CLOSE 2u

/* pixel x of a window-control button's left edge. order from the right end:
   close, maximize, minimize — matching every desktop convention */
static int winbtn_x(int strip_width, int cell_width, unsigned which)
{
    int from_right = (int)(WINBTN_CLOSE - which + 1u) * (int)WINBTN_CELLS * cell_width;
    return strip_width - from_right;
}
/* strip cell where the new-tab button starts; republished every frame
   because it trails the last tab rather than sitting at a fixed offset */
static unsigned g_plus_button_cell = 0;
/* per-slot visual x offset for tab strip slide animation: logical positions
   change instantly on reorder, but the rendered pill eases toward its target
   each frame, which is what makes the motion read as sliding rather than
   teleporting. negative means uninitialized (snap on next frame). */
static float g_tab_anim_x[PTY_HUB_MAX_SESSIONS];
static bool g_tab_anim_valid[PTY_HUB_MAX_SESSIONS];
/* frame clock for time-based easing, plus a flag the strip render sets
   while any tab is still sliding — the main loop reads it to keep
   producing frames, without which the animation only advanced when
   unrelated input happened to arrive (the visible "jank") */
static uint64_t g_tab_anim_clock_ns = 0;
static bool g_tab_anim_in_progress = false;
/* live pointer position while a tab drag is in progress; the floating drag
   pill follows this rather than the slot position */
static float g_tab_drag_mouse_y = 0.0f;
/* left edge of the floating drag pill in strip pixels — preserves the grab
   offset inside the tab so the pill starts exactly where the tab was instead
   of jumping to be centered under the pointer */
static float g_tab_drag_pill_x = 0.0f;
static int g_tab_drag_active_pane = -1;
/* tab order swaps carry the visual slide state with the logical tab identity
   (slot index): without this, two swapping tabs inherit each other's
   animation position and visibly teleport/overlap-jump mid-drag */
static void tab_anim_swap(unsigned a, unsigned b)
{
    if (a == b || a >= PTY_HUB_MAX_SESSIONS || b >= PTY_HUB_MAX_SESSIONS) return;
    float x = g_tab_anim_x[a];
    g_tab_anim_x[a] = g_tab_anim_x[b];
    g_tab_anim_x[b] = x;
    bool valid = g_tab_anim_valid[a];
    g_tab_anim_valid[a] = g_tab_anim_valid[b];
    g_tab_anim_valid[b] = valid;
}
/* logical (post-animation) strip layout per tab slot index, refreshed every
   frame the strip renders: the drag-reorder hit-testing needs the true
   variable-width positions, and recomputing them in the event loop would
   duplicate the layout logic. only valid while the strip is visible */
static int g_tab_logical_x[PTY_HUB_MAX_SESSIONS];
static int g_tab_logical_w[PTY_HUB_MAX_SESSIONS];
static bool g_tab_logical_valid = false;
/* docking feedback state is file-static because the strip renders inside
   present(), a different function from the event loop that hit-tests */
static bool g_dock_target_valid = false;
/* set in the event loop, read in present(): another niatemu window is
   dragging a tab over our strip right now */
static bool g_strip_drop_highlight = false;
static int g_winbtn_hover = -1;
/* settings overlay transition timing. hci guidance for ui animation (nielsen
   norman group, material motion) puts state-change acknowledgment at
   ~100-200ms: long enough to perceive causality, short enough to never feel
   like waiting. 140ms ease-out cubic is used for panel and popup entry */
static uint64_t g_settings_opened_ms = 0;
static bool g_settings_was_active = false;
static int g_popup_expanded_was = -1;
static uint64_t g_popup_opened_ms = 0;
#define UI_ANIM_PANEL_MS 140u
#define UI_ANIM_POPUP_MS 110u

/* ease-out cubic: fast start, gentle settle — the least "busy" curve */
static float anim_ease_out(uint64_t started_ms, unsigned duration_ms)
{
    uint64_t now = SDL_GetTicks();
    if (started_ms == 0 || now < started_ms) return 0.0f;
    float t = (float)(now - started_ms) / (float)duration_ms;
    if (t >= 1.0f) return 1.0f;
    float u = 1.0f - t;
    return 1.0f - u * u * u;
}
static int g_strip_width_px = 0;
static int g_last_window_pixel_height = 0;
static int g_last_cell_width = 0;

static void hamburger_format_key(const UiConfig *config, UiAction action, char *output, size_t capacity)
{
    output[0] = '\0';
    if (capacity < 8) return;
    for (unsigned index = 0; index < config->keybinding_count; index++) {
        const UiKeyBinding *binding = &config->keybindings[index];
        if (binding->action != action) continue;
        size_t used = 0;
        if ((binding->modifiers & UI_KEY_MODIFIER_CTRL) != 0) used += (size_t)snprintf(output + used, capacity - used, "ctrl+");
        if ((binding->modifiers & UI_KEY_MODIFIER_ALT) != 0) used += (size_t)snprintf(output + used, capacity - used, "alt+");
        if ((binding->modifiers & UI_KEY_MODIFIER_SHIFT) != 0) used += (size_t)snprintf(output + used, capacity - used, "shift+");
        uint32_t key = binding->key;
        const char *named = NULL;
        switch (key) {
        case 0x10000001u: named = "ins"; break;
        case 0x10000002u: named = "right"; break;
        case 0x10000003u: named = "left"; break;
        case 0x10000004u: named = "pgup"; break;
        case 0x10000005u: named = "pgdn"; break;
        case 0x10000006u: named = "f11"; break;
        case 0x10000007u: named = "up"; break;
        case 0x10000008u: named = "down"; break;
        case '\r': named = "enter"; break;
        case '\t': named = "tab"; break;
        case ' ': named = "space"; break;
        case 0x1bu: named = "esc"; break;
        default: break;
        }
        if (named != NULL) {
            (void)snprintf(output + used, capacity - used, "%s", named);
        } else if (key >= ' ' && key <= '~') {
            (void)snprintf(output + used, capacity - used, "%c", (char)key);
        } else {
            (void)snprintf(output + used, capacity - used, "key%x", (unsigned)key);
        }
        return;
    }
}

/* Modern GUI dropdown layout: pixel-based, free of the text grid.
   Panel 264px wide, items 28px tall, separators 9px, 6px vertical padding. */
#define HAMBURGER_PANEL_WIDTH 264
#define HAMBURGER_ITEM_HEIGHT 24
#define HAMBURGER_SEPARATOR_HEIGHT 6
#define HAMBURGER_PANEL_PADDING 5
#define HAMBURGER_ITEM_HPADDING 14

static int hamburger_panel_height(void)
{
    int height = HAMBURGER_PANEL_PADDING;
    for (unsigned index = 0; index < HAMBURGER_COUNT; index++) {
        height += HAMBURGER_ITEMS[index].label == NULL ? HAMBURGER_SEPARATOR_HEIGHT : HAMBURGER_ITEM_HEIGHT;
    }
    return height + HAMBURGER_PANEL_PADDING;
}

static void hamburger_geometry(int cell_height, int window_width,
                               unsigned content_rows, int *out_x, int *out_y, int *out_width)
{
    int width = HAMBURGER_PANEL_WIDTH;
    if (width > window_width) width = window_width;
    *out_width = width;
    *out_x = window_width - width - 6;
    if (*out_x < 0) *out_x = 0;
    /* the strip is 1.5 cells tall — anchoring the panel at a single cell
       height opened it over the strip's lower half instead of flush
       beneath it */
    (void)content_rows;
    *out_y = cell_height + cell_height / 2 + 2;
}

/* content-aware panel width: measure the longest label plus its keybinding
   hint so labels are not needlessly truncated in reasonably sized windows */
/* Display-column width of a UTF-8 string (wide characters count as two
   columns). Byte counts are wrong for CJK UI text: every truncation and
   width estimate for translated labels must go through this. */
static unsigned ui_text_columns(const char *text)
{
    unsigned columns = 0;
    TermUtf8Decoder decoder;
    term_utf8_reset(&decoder);
    for (const unsigned char *p = (const unsigned char *)text; *p != 0; p++) {
        uint32_t scalar = 0;
        TermUtf8Result result = term_utf8_feed(&decoder, *p, &scalar);
        if (result == TERM_UTF8_SCALAR) {
            int width = term_unicode_width(scalar);
            columns += width > 0 ? (unsigned)width : 1u;
        } else if (result == TERM_UTF8_INVALID) {
            columns += 1u;
        }
    }
    return columns;
}

/* Truncate a UTF-8 string to at most max_cols display columns, cutting only
   at character boundaries. Returns the byte length to keep. */
static size_t ui_utf8_truncate_columns(const char *text, unsigned max_cols)
{
    unsigned columns = 0;
    size_t byte = 0;
    while (text[byte] != '\0') {
        unsigned char lead = (unsigned char)text[byte];
        size_t length = 1;
        if (lead >= 0xf0u) length = 4;
        else if (lead >= 0xe0u) length = 3;
        else if (lead >= 0xc0u) length = 2;
        uint32_t scalar = 0;
        TermUtf8Decoder decoder;
        term_utf8_reset(&decoder);
        TermUtf8Result result = TERM_UTF8_INCOMPLETE;
        for (size_t index = 0; index < length && text[byte + index] != '\0'; index++) {
            result = term_utf8_feed(&decoder, (uint8_t)text[byte + index], &scalar);
            if (result == TERM_UTF8_SCALAR) break;
            if (result == TERM_UTF8_INVALID) break;
        }
        int width = 1;
        if (result == TERM_UTF8_SCALAR) {
            int measured = term_unicode_width(scalar);
            width = measured > 0 ? measured : 1;
        }
        if (columns + (unsigned)width > max_cols) break;
        columns += (unsigned)width;
        byte += length;
    }
    return byte;
}

static int action_menu_natural_width(const UiConfig *config, int cell_width)
{
    int widest = 0;
    for (unsigned index = 0; index < HAMBURGER_COUNT; index++) {
        if (HAMBURGER_ITEMS[index].label == NULL) continue;
        char keyhint[32];
        hamburger_format_key(config, HAMBURGER_ITEMS[index].action, keyhint, sizeof(keyhint));
        int hint_width = keyhint[0] != '\0' ? (int)strlen(keyhint) * cell_width : 0;
        int label_width = (int)ui_text_columns(tr(HAMBURGER_ITEMS[index].label)) * cell_width;
        int total = label_width + hint_width + 2 * HAMBURGER_ITEM_HPADDING + 26;
        if (total > widest) widest = total;
    }
    if (widest < HAMBURGER_PANEL_WIDTH) widest = HAMBURGER_PANEL_WIDTH;
    return widest;
}

/* Visible-item iteration for scrollable menu panels: items before `scroll`
   are skipped, and only items that fully fit inside `panel_height` are shown.
   Returns the pixel offset of `index` within the panel, or -1 when not visible. */
static int menu_visible_item_offset(unsigned index, unsigned scroll, int panel_height)
{
    int offset = HAMBURGER_PANEL_PADDING;
    for (unsigned scan = scroll; scan < HAMBURGER_COUNT; scan++) {
        int item_height = HAMBURGER_ITEMS[scan].label == NULL ? HAMBURGER_SEPARATOR_HEIGHT : HAMBURGER_ITEM_HEIGHT;
        if (offset + item_height > panel_height - HAMBURGER_PANEL_PADDING) return -1;
        if (scan == index) return offset;
        offset += item_height;
    }
    return -1;
}

/* Largest scroll position that still shows the final items, used to clamp. */
static bool menu_more_below(unsigned scroll, int panel_height)
{
    int offset = HAMBURGER_PANEL_PADDING;
    for (unsigned scan = scroll; scan < HAMBURGER_COUNT; scan++) {
        int item_height = HAMBURGER_ITEMS[scan].label == NULL ? HAMBURGER_SEPARATOR_HEIGHT : HAMBURGER_ITEM_HEIGHT;
        if (offset + item_height > panel_height - HAMBURGER_PANEL_PADDING) return true;
        offset += item_height;
    }
    return false;
}

/* shared geometry for the hamburger dropdown: hit-testing and drawing must
   agree exactly or clicks land on the wrong item */
static void hamburger_menu_geometry(const UiConfig *config, int cell_width, int cell_height,
                                    int window_width, unsigned content_rows,
                                    int *out_x, int *out_y, int *out_width)
{
    hamburger_geometry(cell_height, window_width, content_rows, out_x, out_y, out_width);
    if (config != NULL) {
        int natural_width = action_menu_natural_width(config, cell_width);
        if (natural_width > *out_width) {
            *out_width = natural_width;
            if (*out_width > window_width) *out_width = window_width;
            *out_x = window_width - *out_width - 6;
            if (*out_x < 0) *out_x = 0;
        }
    }
}

static int hamburger_hit(const HamburgerMenu *menu, int cell_width, int cell_height, int window_width,
                         unsigned content_rows, float px, float py, int pixel_height, const UiConfig *config)
{
    if (!menu->active) return -1;
    int x = 0, y = 0, width = 0;
    hamburger_menu_geometry(config, cell_width, cell_height, window_width, content_rows, &x, &y, &width);
    if ((int)px < x || (int)px >= x + width) return -1;
    int natural = hamburger_panel_height();
    int avail = pixel_height - y - 6;
    int panel_height = natural < avail ? natural : avail;
    if (panel_height < HAMBURGER_PANEL_PADDING * 2 + HAMBURGER_ITEM_HEIGHT) return -1;
    int local_y = (int)py - y;
    if (local_y < 0 || local_y >= panel_height) return -1;
    for (unsigned index = menu->scroll; index < HAMBURGER_COUNT; index++) {
        int item_y = menu_visible_item_offset(index, menu->scroll, panel_height);
        if (item_y < 0) break;
        int item_height = HAMBURGER_ITEMS[index].label == NULL ? HAMBURGER_SEPARATOR_HEIGHT : HAMBURGER_ITEM_HEIGHT;
        if (local_y >= item_y && local_y < item_y + item_height) return (int)index;
    }
    return -1;
}


#define CONTEXT_PANEL_WIDTH 280

static bool context_menu_geometry(const ContextMenu *menu, int cell_width, int cell_height,
                                  int pixel_width, int pixel_height,
                                  int *x_pixels, int *y_pixels, int *width_pixels, int *row_height)
{
    (void)cell_width;
    int width = CONTEXT_PANEL_WIDTH;
    int natural = hamburger_panel_height();
    int x = (int)menu->x;
    /* Open downward from the cursor when it fits, otherwise upward; the panel
       never overlaps the top tab strip. */
    int top_limit = cell_height + 2;
    int bottom_limit = pixel_height - 4;
    int space_below = bottom_limit - (int)menu->y;
    int y = (int)menu->y;
    if (natural <= space_below) {
        /* fits below */
    } else {
        int upward = (int)menu->y - natural;
        if (upward >= top_limit) {
            y = upward;
        } else {
            /* neither direction fits fully: use the side with more room */
            int space_above = (int)menu->y - top_limit;
            y = space_above > space_below ? top_limit : (int)menu->y;
            if (space_above <= space_below) y = (int)menu->y;
        }
    }
    if (x + width > pixel_width) x = pixel_width - width - 4;
    if (x < 0) x = 0;
    if (y < top_limit) y = top_limit;
    *x_pixels = x;
    *y_pixels = y;
    *width_pixels = width;
    *row_height = HAMBURGER_ITEM_HEIGHT;
    return true;
}

static int context_menu_hit(const ContextMenu *menu, int cell_width, int cell_height,
                            int pixel_width, int pixel_height, float px, float py)
{
    int x = 0;
    int y = 0;
    int width = 0;
    int row_height = 0;
    if (!context_menu_geometry(menu, cell_width, cell_height, pixel_width, pixel_height,
                               &x, &y, &width, &row_height)) return -1;
    if (px < (float)x || px >= (float)(x + width)) return -1;
    int natural = hamburger_panel_height();
    int avail = pixel_height - y - 4;
    int panel_height = natural < avail ? natural : avail;
    int local_y = (int)py - y;
    if (local_y < 0 || local_y >= panel_height) return -1;
    for (unsigned index = menu->scroll; index < HAMBURGER_COUNT; index++) {
        int item_y = menu_visible_item_offset(index, menu->scroll, panel_height);
        if (item_y < 0) break;
        int item_height = HAMBURGER_ITEMS[index].label == NULL ? HAMBURGER_SEPARATOR_HEIGHT : HAMBURGER_ITEM_HEIGHT;
        if (local_y >= item_y && local_y < item_y + item_height) return (int)index;
    }
    return -1;
}

#define MENU_ACTION_SYNTHETIC_KEY ((SDL_Keycode)0x7ffffffeu)
static UiAction g_menu_synthetic_action = UI_ACTION_NONE;

static bool context_menu_push_action(const UiConfig *config, UiAction action)
{
    if (action == UI_ACTION_NONE) return false;
    for (unsigned index = 0; index < config->keybinding_count; index++) {
        const UiKeyBinding *binding = &config->keybindings[index];
        if (binding->action != action) continue;
        SDL_Event synthetic;
        SDL_zero(synthetic);
        synthetic.type = SDL_EVENT_KEY_DOWN;
        synthetic.key.key = (SDL_Keycode)binding->key;
        synthetic.key.mod = 0;
        if ((binding->modifiers & UI_KEY_MODIFIER_CTRL) != 0) synthetic.key.mod |= SDL_KMOD_CTRL;
        if ((binding->modifiers & UI_KEY_MODIFIER_SHIFT) != 0) synthetic.key.mod |= SDL_KMOD_SHIFT;
        if ((binding->modifiers & UI_KEY_MODIFIER_ALT) != 0) synthetic.key.mod |= SDL_KMOD_ALT;
        synthetic.key.down = true;
        return SDL_PushEvent(&synthetic);
    }
    /* Menu items such as View Crash Log and Erase All Data have no default
       shortcut. Deliver the action through a synthetic keydown carrying the
       out-of-band keycode, resolved at dispatch, instead of silently dropping
       the click when no binding exists. */
    SDL_Event synthetic;
    SDL_zero(synthetic);
    synthetic.type = SDL_EVENT_KEY_DOWN;
    synthetic.key.key = MENU_ACTION_SYNTHETIC_KEY;
    synthetic.key.mod = 0;
    synthetic.key.down = true;
    g_menu_synthetic_action = action;
    if (!SDL_PushEvent(&synthetic)) {
        g_menu_synthetic_action = UI_ACTION_NONE;
        return false;
    }
    return true;
}

static bool scrollbar_hit(TerminalSession sessions[PTY_HUB_MAX_SESSIONS], TerminalTab tabs[PTY_HUB_MAX_SESSIONS],
                          unsigned active_index, uint16_t content_columns, uint16_t content_rows,
                          int cell_width, int cell_height, float x, float y,
                          int *pane_pixel_height_out, int *origin_y_out)
{
    unsigned tab_index = active_tab_index(sessions, active_index);
    SplitLayoutRect rects[SPLIT_LAYOUT_MAX_PANES];
    unsigned count = split_layout_rects(&tabs[tab_index].layout, content_columns, content_rows, rects, SPLIT_LAYOUT_MAX_PANES);
    for (unsigned index = 0; index < count; index++) {
        if (rects[index].pane != (int)active_index) continue;
        int origin_x = (int)rects[index].column * cell_width + (int)g_pad_x;
        int origin_y = (int)rects[index].row * cell_height + (int)g_pad_y + cell_height;
        int pane_width = (int)rects[index].columns * cell_width;
        int pane_height = (int)rects[index].rows * cell_height;
        int track_x = origin_x + pane_width - 5;
        if ((int)x < track_x || (int)x >= origin_x + pane_width) return false;
        if ((int)y < origin_y || (int)y >= origin_y + pane_height) return false;
        if (term_scrollback_count(sessions[active_index].terminal) == 0) return false;
        *pane_pixel_height_out = pane_height;
        *origin_y_out = origin_y;
        return true;
    }
    return false;
}

static bool shell_integration_write_rc(char *path, size_t capacity)
{
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    char dir[512];
    if (runtime != NULL && runtime[0] != '\0') {
        (void)snprintf(dir, sizeof(dir), "%s/niatemu", runtime);
    } else {
        (void)snprintf(dir, sizeof(dir), "/tmp/niatemu-%u", (unsigned)getuid());
    }
    if (mkdir(dir, 0700) != 0 && errno != EEXIST) return false;
    (void)chmod(dir, 0700);
    if ((size_t)snprintf(path, capacity, "%s/bash-integration.bash", dir) >= capacity) return false;
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    const char *position = NIATEMU_BASH_INTEGRATION;
    size_t remaining = strlen(NIATEMU_BASH_INTEGRATION);
    while (remaining != 0) {
        ssize_t written = write(fd, position, remaining);
        if (written < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return false;
        }
        position += (size_t)written;
        remaining -= (size_t)written;
    }
    close(fd);
    return true;
}

static char g_integration_rc[512] = "";
static char g_integration_command[1024] = "";

static bool close_needs_confirmation(const PosixPty *pty)
{
    if (pty == NULL || pty->child <= 0 || pty->master < 0) return false;
    pid_t foreground = tcgetpgrp(pty->master);
    if (foreground <= 0) return false;
    return foreground != pty->child;
}

static bool shell_is_bash(const char *shell)
{
    const char *base = strrchr(shell, '/');
    base = base != NULL ? base + 1 : shell;
    return strcmp(base, "bash") == 0;
}

static void session_pty_close(PosixPty *pty)
{
#ifdef NIATEMU_ISOLATED
    /* Both values are borrowed. term_free unregisters the bridge before
       closing it, and the parser client handles its own child. */
    *pty = (PosixPty){.master = -1, .child = -1};
#else
    posix_pty_close(pty);
#endif
}

static bool terminal_session_create(TerminalSession *session, const TermConfig *config,
                                    const UiConfig *ui_config, SessionBroker *broker,
                                    PtyHub *hub, uint16_t columns, uint16_t rows,
                                    const char *working_directory, const char *command)
{
    session->pty = (PosixPty){.master = -1, .child = -1};
    const char *effective_command = command;
    if (effective_command == NULL && g_integration_command[0] != '\0') {
        effective_command = g_integration_command;
    }
#ifdef NIATEMU_ISOLATED
    /* the parser spawns the shell — hand the per-terminal command and
       working directory to the shim before the terminal (and its parser)
       comes into existence */
    iso_shim_set_next_command(effective_command, working_directory);
#endif
    TermError error = TERM_ERROR_NONE;
    session->terminal = term_new(config, &error);
    if (session->terminal == NULL) return false;
    term_set_initial_colors(session->terminal, ui_config->foreground, ui_config->background,
                            (const uint8_t (*)[3])ui_config->palette);
    term_set_color_scheme_dark(session->terminal, platform_color_scheme_dark(ui_config));
#ifdef NIATEMU_ISOLATED
    /* the parser process owns the real pty — this session's pty struct is
       a facade: master is the shim's input bridge, child is the parser
       (its death is the session's death) */
    (void)effective_command;
    session->pty.master = iso_shim_input_fd(session->terminal);
    session->pty.child = iso_shim_child_pid(session->terminal);
    session->pty.owns_child = false; /* parser is the broker's child to reap */
    bool spawned = session->pty.master >= 0 && session->pty.child > 0;
    (void)broker; (void)columns; (void)rows; (void)working_directory;
#else
    bool spawned = effective_command != NULL
        ? session_broker_spawn_command(broker, &session->pty, columns, rows, working_directory, effective_command)
        : session_broker_spawn_cwd(broker, &session->pty, columns, rows, working_directory);
#endif
    if (!spawned) {
        term_free(session->terminal);
        session->terminal = NULL;
        return false;
    }
    session->hub_slot = pty_hub_attach(hub, session->pty.master);
    if (session->hub_slot < 0) {
        session_pty_close(&session->pty);
        term_free(session->terminal);
        session->terminal = NULL;
        return false;
    }
    if (working_directory != NULL) {
        size_t length = strlen(working_directory);
        if (length < sizeof(session->fallback_working_directory)) {
            memcpy(session->fallback_working_directory, working_directory, length + 1u);
        }
    }
    session->active = true;
    session->ui.previous_scrollback_count = term_scrollback_count(session->terminal);
    session->ui.previous_scrollback_epoch = term_scrollback_epoch(session->terminal);
    return true;
}

static bool create_new_tab_session(TerminalSession sessions[PTY_HUB_MAX_SESSIONS],
                                   TerminalTab tabs[PTY_HUB_MAX_SESSIONS],
                                   const TermConfig *config, const UiConfig *ui_config,
                                   SessionBroker *broker, PtyHub *hub,
                                   const char *directory, const char *command,
                                   unsigned *out_slot)
{
    unsigned slot = PTY_HUB_MAX_SESSIONS;
    unsigned tab_slot = PTY_HUB_MAX_SESSIONS;
    /* display order follows slot order, so recycling the lowest free tab
       slot makes a fresh tab pop in wherever a long-dead tab used to be —
       close tab 1 of 3 and the next new tab appears at the FRONT. chrome
       appends new tabs at the end: prefer the first free slot beyond the
       highest active one, and only fall back to holes once the tail is
       exhausted */
    int highest_active_tab = -1;
    for (unsigned index = 0; index < PTY_HUB_MAX_SESSIONS; index++) {
        if (tabs[index].active) highest_active_tab = (int)index;
    }
    for (unsigned index = 0; index < PTY_HUB_MAX_SESSIONS; index++) {
        if (!sessions[index].active && slot == PTY_HUB_MAX_SESSIONS) slot = index;
        if (!tabs[index].active && tab_slot == PTY_HUB_MAX_SESSIONS &&
            (int)index > highest_active_tab) {
            tab_slot = index;
        }
    }
    if (tab_slot == PTY_HUB_MAX_SESSIONS) {
        for (unsigned index = 0; index < PTY_HUB_MAX_SESSIONS; index++) {
            if (!tabs[index].active) {
                tab_slot = index;
                break;
            }
        }
    }
    if (slot == PTY_HUB_MAX_SESSIONS || tab_slot == PTY_HUB_MAX_SESSIONS) return false;
    if (!terminal_session_create(&sessions[slot], config, ui_config, broker, hub,
                                 config->columns, config->rows, directory, command)) return false;
    tabs[tab_slot].active = true;
    tabs[tab_slot].custom_title[0] = '\0';
    split_layout_init(&tabs[tab_slot].layout, (int)slot);
    /* a recycled slot holds a brand-new tab: snap it to its logical
       position instead of sliding in from the previous tab's old x */
    if (tab_slot < PTY_HUB_MAX_SESSIONS) g_tab_anim_valid[tab_slot] = false;
    sessions[slot].tab_index = (int)tab_slot;
    if (directory != NULL) {
        snprintf(sessions[slot].fallback_working_directory,
                 sizeof(sessions[slot].fallback_working_directory), "%s", directory);
    }
    *out_slot = slot;
    return true;
}

static bool split_active_pane(TerminalSession sessions[PTY_HUB_MAX_SESSIONS],
                              TerminalTab tabs[PTY_HUB_MAX_SESSIONS],
                              unsigned active_index, bool vertical,
                              const TermConfig *base_config, const UiConfig *ui_config,
                              SessionBroker *broker, PtyHub *hub,
                              uint16_t content_columns, uint16_t content_rows,
                              unsigned *out_slot)
{
    unsigned tab_index = active_tab_index(sessions, active_index);
    TerminalTab *tab = &tabs[tab_index];
    int leaf = split_layout_find_leaf(&tab->layout, (int)active_index);
    if (leaf < 0) return false;
    unsigned slot = PTY_HUB_MAX_SESSIONS;
    for (unsigned index = 0; index < PTY_HUB_MAX_SESSIONS; index++) {
        if (!sessions[index].active) {
            slot = index;
            break;
        }
    }
    if (slot == PTY_HUB_MAX_SESSIONS) return false;
    int new_node = split_layout_split(&tab->layout, leaf, (int)slot, vertical);
    if (new_node < 0) return false;
    SplitLayoutRect rects[SPLIT_LAYOUT_MAX_PANES];
    unsigned count = split_layout_rects(&tab->layout, content_columns, content_rows, rects, SPLIT_LAYOUT_MAX_PANES);
    uint16_t pane_columns = 0;
    uint16_t pane_rows = 0;
    for (unsigned index = 0; index < count; index++) {
        if (rects[index].pane == (int)slot) {
            pane_columns = rects[index].columns;
            pane_rows = rects[index].rows;
        }
    }
    if (pane_columns < 4u || pane_rows < 2u) {
        split_layout_close(&tab->layout, new_node);
        return false;
    }
    char inherited_directory[1024];
    const char *directory = sessions[active_index].fallback_working_directory;
    if (term_working_directory_copy(sessions[active_index].terminal, inherited_directory, sizeof(inherited_directory)) != 0) {
        directory = inherited_directory;
    }
    TermConfig pane_config = *base_config;
    pane_config.columns = pane_columns;
    pane_config.rows = pane_rows;
    if (!terminal_session_create(&sessions[slot], &pane_config, ui_config, broker, hub,
                                 pane_columns, pane_rows, directory, NULL)) {
        split_layout_close(&tab->layout, new_node);
        return false;
    }
    sessions[slot].tab_index = (int)tab_index;
    tab->layout.active_node = new_node;
    sync_tab_layout(tabs, tab_index, sessions, content_columns, content_rows);
    *out_slot = slot;
    return true;
}

#ifdef NIATEMU_ISOLATED
static uint64_t view_expiry_ms;
#endif

static void terminal_session_close(TerminalSession *session, PtyHub *hub)
{
    if (!session->active) return;
    paste_prompt_clear(&session->ui.paste_prompt);
    free(session->ui.osc52_prompt.text);
    session->ui.osc52_prompt.text = NULL;
    session->ui.osc52_prompt.active = false;
    session->ui.close_confirm.active = false;
    session->ui.erase_confirm.active = false;
    session->active = false;
    if (session->hub_slot >= 0) {
        pty_hub_deactivate(hub, (unsigned)session->hub_slot);
        session->hub_slot = -1;
    }
    session_pty_close(&session->pty);
    free(session->ui.selection.text);
    session->ui.selection.text = NULL;
    platform_image_release_session(session->terminal);
#ifdef NIATEMU_ISOLATED
    if (iso_shim_recycle_view(session->terminal)) view_expiry_ms = SDL_GetTicks() + 3000u;
#endif
    term_free(session->terminal);
    session->terminal = NULL;
}

/* The target window owns the live shell: drop our local resources without
   signalling the child. In isolated mode the shim also relinquished it. */
static void terminal_session_release_ownership(TerminalSession *session, PtyHub *hub)
{
    session->pty.child = -1;
    terminal_session_close(session, hub);
}

/* pixel height of the tab strip, recomputed per frame; hit tests read the
   same value so layout and clicks always agree */
static int g_strip_height_px = 0;

/* the renderer surface is (rows + 2) cells tall — the +2 reserve covers the
   tab strip — so row counts derived from the content area alone can exceed
   the window by up to half a cell at boundary sizes. clamp so the full
   renderer surface always fits inside the window; the excess row was
   invisible in the blit path anyway, and the zero-copy bind requires it. */
static uint16_t clamp_rows_to_window(uint16_t rows, int cell_h_px, int pixel_height)
{
    if (cell_h_px <= 0) return rows;
    int fit = (pixel_height - (int)(2u * g_pad_y)) / cell_h_px - 2;
    if (fit < 1) fit = 1;
    if ((int)rows > fit) rows = (uint16_t)fit;
    return rows;
}


static void active_pane_mouse_origin(TermRenderer *renderer,
                                     TerminalSession sessions[PTY_HUB_MAX_SESSIONS],
                                     TerminalTab tabs[PTY_HUB_MAX_SESSIONS], unsigned active_index,
                                     uint16_t content_columns, uint16_t content_rows,
                                     float *origin_x, float *origin_y)
{
    SplitLayoutRect rect = {0};
    if (active_pane_rect(tabs, sessions, active_index,
                         content_columns, content_rows, &rect)) {
        *origin_x = (float)((int)rect.column * term_renderer_cell_width(renderer)) + (float)g_pad_x;
        *origin_y = (float)((int)rect.row * term_renderer_cell_height(renderer)) + (float)g_pad_y +
                    (float)(g_strip_height_px != 0 ? g_strip_height_px : term_renderer_cell_height(renderer));
    } else {
        *origin_x = 0.0f;
        *origin_y = 0.0f;
    }
}

static uint16_t mouse_cell_coordinate(float position, int cell_size, uint16_t limit)
{
    if (cell_size <= 0 || limit == 0) {
        return 0;
    }
    /* clamp in float before converting: casting a negative (or NaN/inf)
       float to an integer type is undefined behavior, and pointer capture
       makes negative window-local coordinates routine during drags. */
    if (!(position > 0.0f)) return 0;
    float max_position = (float)cell_size * (float)limit;
    if (position >= max_position) return (uint16_t)(limit - 1u);
    return (uint16_t)(position / (float)cell_size);
}

static void selection_clear_text(SelectionState *selection)
{
    free(selection->text);
    selection->text = NULL;
}

static void selection_finish(SelectionState *selection, TermTerminal *terminal, uint16_t scroll_offset, bool copy_to_clipboard)
{
    selection_clear_text(selection);
    if (!selection->active) {
        return;
    }
    (void)scroll_offset;
    size_t required = selection->rectangular
        ? term_logical_copy_rectangular(terminal,
                                        selection->anchor_row, selection->anchor_column,
                                        selection->current_row, selection->current_column,
                                        NULL, 0)
        : term_logical_copy_text(terminal,
                                 selection->anchor_row, selection->anchor_column,
                                 selection->current_row, selection->current_column,
                                 NULL, 0);
    if (required == 0) {
        selection->active = false;
        return;
    }
    size_t copy_length = required;
    if (copy_length > MAX_SELECTION_COPY_BYTES) {
        copy_length = MAX_SELECTION_COPY_BYTES;
    }
    char *text = malloc(copy_length + 1u);
    if (text == NULL) {
        selection->active = false;
        return;
    }
    if (selection->rectangular) {
        (void)term_logical_copy_rectangular(terminal,
                                            selection->anchor_row, selection->anchor_column,
                                            selection->current_row, selection->current_column,
                                            (uint8_t *)text, copy_length + 1u);
    } else {
        (void)term_logical_copy_text(terminal,
                                     selection->anchor_row, selection->anchor_column,
                                     selection->current_row, selection->current_column,
                                     (uint8_t *)text, copy_length + 1u);
    }
    selection->text = text;
    (void)SDL_SetPrimarySelectionText(text);
    if (copy_to_clipboard || (term_modes(terminal) & TERM_MODE_SELECT_TO_CLIPBOARD) != 0) {
        (void)SDL_SetClipboardText(text);
    }
}


static void search_clear(SearchState *search)
{
    search->query_length = 0;
    search->query[0] = '\0';
    search->match_valid = false;
}

static void search_backspace(SearchState *search)
{
    if (search->query_length == 0) {
        return;
    }
    search->query_length--;
    while (search->query_length != 0 &&
           ((uint8_t)search->query[search->query_length] & 0xc0u) == 0x80u) {
        search->query_length--;
    }
    search->query[search->query_length] = '\0';
}

static uint32_t logical_row_count(const TermTerminal *terminal)
{
    return term_scrollback_count(terminal) + term_rows(terminal);
}

static void vi_scroll_to_row(TermTerminal *terminal, const ViState *vi, uint16_t *scroll_offset)
{
    uint32_t scrollback = term_scrollback_count(terminal);
    uint32_t top = scrollback - *scroll_offset;
    uint32_t rows = term_rows(terminal);
    if (vi->row < top) {
        *scroll_offset = vi->row < scrollback ? (uint16_t)(scrollback - vi->row) : 0;
    } else if (vi->row >= top + rows) {
        uint32_t desired_top = vi->row - rows + 1u;
        *scroll_offset = desired_top < scrollback ? (uint16_t)(scrollback - desired_top) : 0;
    }
}

static void vi_move(TermTerminal *terminal, ViState *state, SelectionState *selection, int row_delta, int column_delta, uint16_t *scroll_offset, bool *dirty)
{
    uint32_t rows = logical_row_count(terminal);
    int64_t row = (int64_t)state->row + row_delta;
    int32_t column = (int32_t)state->column + column_delta;
    if (row < 0) row = 0;
    if ((uint64_t)row >= rows) row = rows != 0 ? (int64_t)rows - 1 : 0;
    if (column < 0) column = 0;
    if (column >= term_columns(terminal)) column = term_columns(terminal) - 1;
    state->row = (uint32_t)row;
    state->column = (uint16_t)column;
    vi_scroll_to_row(terminal, state, scroll_offset);
    if (state->selecting) {
        selection->current_row = state->row;
        selection->current_column = state->column;
    }
    *dirty = true;
}

static void jump_prompt(TermTerminal *terminal, uint16_t *scroll_offset, bool backward, bool *dirty)
{
    uint16_t count = term_prompt_mark_count(terminal);
    if (count == 0) return;
    uint32_t scrollback = term_scrollback_count(terminal);
    uint32_t current_top = scrollback - *scroll_offset;
    uint32_t target = 0;
    bool found = false;
    if (backward) {
        for (uint16_t i = count; i > 0; i--) {
            uint32_t mark = term_prompt_mark(terminal, (uint16_t)(i - 1u));
            if (mark < current_top || (*scroll_offset == 0 && mark < scrollback + term_rows(terminal))) {
                target = mark;
                found = true;
                break;
            }
        }
    } else {
        for (uint16_t i = 0; i < count; i++) {
            uint32_t mark = term_prompt_mark(terminal, i);
            if (mark > current_top) {
                target = mark;
                found = true;
                break;
            }
        }
    }
    if (!found) return;
    if (target < scrollback) {
        *scroll_offset = (uint16_t)(scrollback - target);
    } else {
        *scroll_offset = 0;
    }
    *dirty = true;
}

static void search_scroll_to_match(TermTerminal *terminal, SearchState *search,
                                   uint16_t *scroll_offset, uint32_t line_index)
{
    search->match_valid = true;
    search->match_line = line_index;
    uint32_t scrollback = term_scrollback_count(terminal);
    uint32_t rows = term_rows(terminal);
    uint32_t context = rows / 3u;
    uint32_t desired_top = line_index > context ? line_index - context : 0;
    int64_t offset = (int64_t)scrollback - (int64_t)desired_top;
    if (offset < 0) offset = 0;
    if (offset > (int64_t)scrollback) offset = (int64_t)scrollback;
    *scroll_offset = (uint16_t)offset;
}

static uint8_t ascii_lower_byte(uint8_t byte)
{
    return byte >= 'A' && byte <= 'Z' ? (uint8_t)(byte + ('a' - 'A')) : byte;
}

static const char *search_smart_strstr(const char *line, const char *query)
{
    bool query_has_uppercase = false;
    for (const uint8_t *byte = (const uint8_t *)query; *byte != 0; byte++) {
        if (*byte >= 'A' && *byte <= 'Z') {
            query_has_uppercase = true;
            break;
        }
    }
    if (query_has_uppercase) return strstr(line, query);
    size_t query_length = strlen(query);
    if (query_length == 0) return line;
    for (const char *position = line; *position != '\0'; position++) {
        size_t index = 0;
        while (index < query_length && position[index] != '\0' &&
               ascii_lower_byte((uint8_t)position[index]) == ascii_lower_byte((uint8_t)query[index])) {
            index++;
        }
        if (index == query_length) return position;
    }
    return NULL;
}

static void update_search_direction(TermTerminal *terminal, SearchState *search,
                                    uint16_t *scroll_offset, bool advance, bool older)
{
    bool had_match = search->match_valid;
    search->match_valid = false;
    advance = advance && had_match;
    if (search->query_length == 0) {
        return;
    }
    enum { LINE_CAPACITY = 160 * 16 * 4 + 1 };
    char line[LINE_CAPACITY];
    uint32_t total = term_scrollback_count(terminal) + term_rows(terminal);
    if (total == 0) return;
    uint32_t previous_match = search->match_line;
    if (older) {
        int64_t start = advance && previous_match != 0 ? (int64_t)previous_match - 1 :
                        advance && previous_match == 0 ? -1 : (int64_t)total - 1;
        for (int64_t line_index = start; line_index >= 0; line_index--) {
            (void)term_line_copy_text(terminal, (uint32_t)line_index, (uint8_t *)line, sizeof(line));
            if (search_smart_strstr(line, search->query) != NULL) {
                search_scroll_to_match(terminal, search, scroll_offset, (uint32_t)line_index);
                return;
            }
        }
    } else {
        uint32_t start = advance ? previous_match + 1u : 0u;
        for (uint32_t line_index = start; line_index < total; line_index++) {
            (void)term_line_copy_text(terminal, line_index, (uint8_t *)line, sizeof(line));
            if (search_smart_strstr(line, search->query) != NULL) {
                search_scroll_to_match(terminal, search, scroll_offset, (uint32_t)line_index);
                return;
            }
        }
    }
}

static void update_search(TermTerminal *terminal, SearchState *search, uint16_t *scroll_offset)
{
    update_search_direction(terminal, search, scroll_offset, false, true);
}

static unsigned utf8_columns_of(const char *text, size_t byte_length)
{
    unsigned column = 0;
    TermUtf8Decoder decoder;
    term_utf8_reset(&decoder);
    for (size_t position = 0; position < byte_length; position++) {
        uint32_t scalar = 0;
        TermUtf8Result result = term_utf8_feed(&decoder, (uint8_t)text[position], &scalar);
        if (result != TERM_UTF8_SCALAR) continue;
        int char_width = term_unicode_width(scalar);
        column += char_width == 2 ? 2u : 1u;
    }
    return column;
}

/* Theme-adaptive chrome palette: the tab strip, buttons and overlays derive
   their surfaces from the terminal theme's background/foreground so chrome
   never clashes with light themes. Dark themes keep the refined muted look;
   light themes get airy light surfaces with the same hierarchy. Computed once
   per frame (ui_chrome_update) because the UI thread is single-threaded. */
typedef struct {
    uint8_t strip_bg[3];       /* tab strip surface */
    uint8_t strip_border[3];   /* strip bottom hairline */
    uint8_t tab_active_bg[3];  /* active tab pill */
    uint8_t tab_hover_bg[3];   /* hover/idle raised surface */
    uint8_t tab_text_active[3];
    uint8_t tab_text_dim[3];
    uint8_t close_x_active[3];
    uint8_t close_x_dim[3];
    uint8_t icon[3];           /* button glyph color */
    uint8_t accent[3];         /* accent underline, badges, labels */
    uint8_t accent_text[3];    /* text drawn on accent surfaces */
    uint8_t panel_bg[3];       /* floating panels/menus */
    uint8_t text_primary[3];
    uint8_t text_secondary[3];
    uint8_t separator[3];
    bool light;
} UiChrome;

static UiChrome g_chrome;

static uint8_t ui_channel_delta(uint8_t base, int delta)
{
    int v = (int)base + delta;
    if (v < 0) v = 0;
    if (v > 255) v = 255;
    return (uint8_t)v;
}

static void ui_chrome_set(uint8_t out[3], uint8_t r, uint8_t g, uint8_t b)
{
    out[0] = r; out[1] = g; out[2] = b;
}

static void ui_chrome_shift(uint8_t out[3], const uint8_t base[3], int delta)
{
    out[0] = ui_channel_delta(base[0], delta);
    out[1] = ui_channel_delta(base[1], delta);
    out[2] = ui_channel_delta(base[2], delta);
}

static void ui_chrome_update(const UiConfig *config)
{
    const uint8_t *bg = config->background;
    const uint8_t *fg = config->foreground;
    unsigned lum = (unsigned)bg[0] * 299u + (unsigned)bg[1] * 587u + (unsigned)bg[2] * 114u;
    bool light = lum > 128000u;
    g_chrome.light = light;
    int dir = light ? -1 : 1;
    /* surfaces: strip slightly raised/sunken vs terminal bg, active tab more so */
    ui_chrome_shift(g_chrome.strip_bg, bg, 7 * dir);
    ui_chrome_shift(g_chrome.strip_border, bg, 26 * dir);
    ui_chrome_shift(g_chrome.tab_active_bg, bg, 18 * dir);
    ui_chrome_shift(g_chrome.tab_hover_bg, bg, 11 * dir);
    ui_chrome_shift(g_chrome.panel_bg, bg, 8 * dir);
    /* text: foreground full-strength for active, mixed toward bg when dim */
    ui_chrome_set(g_chrome.tab_text_active, fg[0], fg[1], fg[2]);
    ui_chrome_set(g_chrome.text_primary, fg[0], fg[1], fg[2]);
    for (int c = 0; c < 3; c++) {
        g_chrome.tab_text_dim[c] = (uint8_t)(((unsigned)fg[c] * 55u + (unsigned)bg[c] * 45u) / 100u);
        g_chrome.text_secondary[c] = (uint8_t)(((unsigned)fg[c] * 60u + (unsigned)bg[c] * 40u) / 100u);
    }
    ui_chrome_shift(g_chrome.close_x_active, fg, 0);
    for (int c = 0; c < 3; c++) {
        g_chrome.close_x_dim[c] = (uint8_t)(((unsigned)fg[c] * 45u + (unsigned)bg[c] * 55u) / 100u);
    }
    ui_chrome_set(g_chrome.icon, fg[0], fg[1], fg[2]);
    /* accent: the calm blue tuned for both themes; slightly deeper on light
       surfaces so the underline and badges keep contrast */
    if (light) {
        ui_chrome_set(g_chrome.accent, 62, 108, 178);
        ui_chrome_set(g_chrome.accent_text, 255, 255, 255);
    } else {
        ui_chrome_set(g_chrome.accent, 92, 138, 200);
        ui_chrome_set(g_chrome.accent_text, 18, 20, 28);
    }
    ui_chrome_shift(g_chrome.separator, bg, 24 * dir);
}
#define CHROME_STRIP_BG g_chrome.strip_bg[0], g_chrome.strip_bg[1], g_chrome.strip_bg[2]
#define CHROME_STRIP_BORDER g_chrome.strip_border[0], g_chrome.strip_border[1], g_chrome.strip_border[2]
#define CHROME_TAB_ACTIVE_BG g_chrome.tab_active_bg[0], g_chrome.tab_active_bg[1], g_chrome.tab_active_bg[2]
#define CHROME_TAB_HOVER_BG g_chrome.tab_hover_bg[0], g_chrome.tab_hover_bg[1], g_chrome.tab_hover_bg[2]
#define CHROME_TAB_TEXT_ACTIVE g_chrome.tab_text_active[0], g_chrome.tab_text_active[1], g_chrome.tab_text_active[2]
#define CHROME_TAB_TEXT_DIM g_chrome.tab_text_dim[0], g_chrome.tab_text_dim[1], g_chrome.tab_text_dim[2]
#define CHROME_CLOSE_ACTIVE g_chrome.close_x_active[0], g_chrome.close_x_active[1], g_chrome.close_x_active[2]
#define CHROME_CLOSE_DIM g_chrome.close_x_dim[0], g_chrome.close_x_dim[1], g_chrome.close_x_dim[2]
#define CHROME_ICON g_chrome.icon[0], g_chrome.icon[1], g_chrome.icon[2]
#define CHROME_ACCENT g_chrome.accent[0], g_chrome.accent[1], g_chrome.accent[2]
#define CHROME_ACCENT_TEXT g_chrome.accent_text[0], g_chrome.accent_text[1], g_chrome.accent_text[2]
#define CHROME_PANEL_BG g_chrome.panel_bg[0], g_chrome.panel_bg[1], g_chrome.panel_bg[2]
#define CHROME_TEXT_PRIMARY g_chrome.text_primary[0], g_chrome.text_primary[1], g_chrome.text_primary[2]
#define CHROME_TEXT_SECONDARY g_chrome.text_secondary[0], g_chrome.text_secondary[1], g_chrome.text_secondary[2]
#define CHROME_SEPARATOR g_chrome.separator[0], g_chrome.separator[1], g_chrome.separator[2]

static void render_search_overlay(TermRenderer *renderer,
                                  TermTerminal *terminal, const SearchState *search,
                                  uint16_t scroll_offset, int origin_x, int origin_y)
{
    if (!search->active || search->query_length == 0) {
        return;
    }
    uint32_t scrollback = term_scrollback_count(terminal);
    uint32_t top = scrollback - scroll_offset;
    int cell_width = term_renderer_cell_width(renderer);
    int cell_height = term_renderer_cell_height(renderer);
    enum { LINE_CAPACITY = 160 * 16 * 4 + 1 };
    char line[LINE_CAPACITY];
    uint32_t rows = term_rows(terminal);
    uint32_t columns = term_columns(terminal);
    for (uint32_t visible = 0; visible < rows; visible++) {
        uint32_t logical = top + visible;
        (void)term_line_copy_text(terminal, logical, (uint8_t *)line, sizeof(line));
        const char *position = line;
        unsigned matches = 0;
        for (;;) {
            const char *match = search_smart_strstr(position, search->query);
            if (match == NULL || matches >= 16u) break;
            size_t before = (size_t)(match - line);
            unsigned start_column = utf8_columns_of(line, before);
            unsigned query_columns = utf8_columns_of(match, strlen(search->query));
            if (query_columns == 0) query_columns = 1;
            if (start_column < columns) {
                bool is_current = search->match_valid && logical == search->match_line;
                term_renderer_blend_rect(renderer,
                                         origin_x + (int)start_column * cell_width,
                                         origin_y + (int)visible * cell_height,
                                         (int)query_columns * cell_width,
                                         cell_height,
                                         220, 180, 40, is_current ? 140 : 55);
            }
            position = match + 1;
            matches++;
        }
    }
}

static void normalized_selection(const SelectionState *selection,
                                 uint32_t *start_row, uint16_t *start_column,
                                 uint32_t *end_row, uint16_t *end_column)
{
    if (selection->anchor_row < selection->current_row ||
        (selection->anchor_row == selection->current_row && selection->anchor_column <= selection->current_column)) {
        *start_row = selection->anchor_row;
        *start_column = selection->anchor_column;
        *end_row = selection->current_row;
        *end_column = selection->current_column;
    } else {
        *start_row = selection->current_row;
        *start_column = selection->current_column;
        *end_row = selection->anchor_row;
        *end_column = selection->anchor_column;
    }
}

/* identity of the selection overlay: any change means the previously
   blended highlight must be repainted away exactly once */
static uint64_t selection_overlay_key(const SelectionState *selection,
                                      uint16_t scroll_offset, unsigned active_index)
{
    if (selection == NULL || !selection->active) return 0;
    uint32_t start_row, end_row;
    uint16_t start_column, end_column;
    normalized_selection(selection, &start_row, &start_column, &end_row, &end_column);
    uint64_t values[] = {
        start_row, end_row, start_column, end_column,
        selection->rectangular ? 1u : 0u, scroll_offset, active_index,
    };
    uint64_t hash = 1469598103934665603ull;
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
        hash = (hash ^ values[i]) * 1099511628211ull;
    }
    return hash;
}

static void render_selection_overlay(TermRenderer *renderer,
                                     TermTerminal *terminal, const SelectionState *selection,
                                     uint16_t scroll_offset, int origin_x, int origin_y)
{
    if (!selection->active) {
        return;
    }
    uint32_t start_row, end_row;
    uint16_t start_column, end_column;
    normalized_selection(selection, &start_row, &start_column, &end_row, &end_column);
    uint32_t scrollback = term_scrollback_count(terminal);
    uint32_t top = scrollback - scroll_offset;
    int cell_width = term_renderer_cell_width(renderer);
    int cell_height = term_renderer_cell_height(renderer);
    for (uint32_t row = start_row; row <= end_row; row++) {
        if (row < top || row >= top + term_rows(terminal)) {
            if (row == UINT32_MAX) break;
            continue;
        }
        uint32_t visible_row = row - top;
        /* rows skipped by the renderer cache still hold the previous
           selection blend; re-blending would compound the alpha */
        if (!term_renderer_row_redrawn(renderer, (uint16_t)visible_row)) {
            if (row == UINT32_MAX) break;
            continue;
        }
        uint16_t first = row == start_row ? start_column : 0;
        uint16_t last = row == end_row ? end_column : (uint16_t)(term_columns(terminal) - 1);
        if (selection->rectangular) {
            first = selection->anchor_column < selection->current_column ? selection->anchor_column : selection->current_column;
            last = selection->anchor_column < selection->current_column ? selection->current_column : selection->anchor_column;
        }
        term_renderer_blend_rect(renderer,
                                 origin_x + (int)first * cell_width,
                                 origin_y + (int)visible_row * cell_height,
                                 (int)(last - first + 1) * cell_width,
                                 cell_height,
                                 CHROME_ACCENT, 90);
        if (row == UINT32_MAX) break;
    }
}


static void presenter_destroy(Presenter *presenter)
{
    term_renderer_end_zoom(&presenter->zoom_cache);
    free(presenter->fb_stamps);
    presenter->fb_stamps = NULL;
    if (presenter->texture != NULL) {
        SDL_DestroyTexture(presenter->texture);
        presenter->texture = NULL;
    }
    if (presenter->renderer != NULL) {
        SDL_DestroyRenderer(presenter->renderer);
        presenter->renderer = NULL;
    }
}

static SDL_Texture *presenter_create_texture(Presenter *presenter, TermRenderer *renderer)
{
    if (presenter->renderer == NULL) {
        return NULL;
    }
    return SDL_CreateTexture(presenter->renderer,
                             SDL_PIXELFORMAT_ARGB8888,
                             SDL_TEXTUREACCESS_STREAMING,
                             term_renderer_pixel_width(renderer),
                             term_renderer_pixel_height(renderer));
}

static void session_restore_title(TerminalSession *session, const char *title)
{
    if (title == NULL || title[0] == '\0') return;
    char sequence[320];
    int length = snprintf(sequence, sizeof(sequence), "\x1b]0;%.255s\x07", title);
    if (length > 0) term_write(session->terminal, (const uint8_t *)sequence, (size_t)length);
}

/* recently-closed tab history, chrome-style: each entry snapshots the tab's
   title, working directory and trailing scrollback at close time so the tab
   can be reopened later. the shell process itself is gone for good — reopen
   spawns a fresh shell in the same directory with the scrollback and title
   restored, which is the closest a terminal can get to chrome's
   reopen-closed-tab. ring of 16 entries per window, matching the order of
   magnitude chrome keeps (25) without unbounded memory */
#define CLOSED_TAB_HISTORY_MAX 16u
typedef struct ClosedTabEntry {
    bool present;
    bool renamed;
    char title[256];
    char working_directory[1024];
    uint8_t scrollback[WORKSPACE_SCROLLBACK_CAPACITY];
    size_t scrollback_length;
} ClosedTabEntry;

static ClosedTabEntry g_closed_tabs[CLOSED_TAB_HISTORY_MAX];
static unsigned g_closed_tabs_head = 0;
static unsigned g_closed_tabs_count = 0;

static void closed_tab_history_push(TerminalSession *session, const char *custom_title)
{
    if (session == NULL || session->terminal == NULL) return;
    ClosedTabEntry *entry = &g_closed_tabs[g_closed_tabs_head];
    memset(entry, 0, sizeof(*entry));
    entry->present = true;
    /* a user-assigned rename outranks the escape-sequence title: it is the
       name the user actually knew the tab by */
    entry->renamed = custom_title != NULL && custom_title[0] != '\0';
    const char *title = entry->renamed ? custom_title : term_title(session->terminal);
    snprintf(entry->title, sizeof(entry->title), "%s", title != NULL ? title : "");
    char osc7_directory[1024];
    if (term_working_directory_copy(session->terminal, osc7_directory, sizeof(osc7_directory)) != 0) {
        snprintf(entry->working_directory, sizeof(entry->working_directory), "%s", osc7_directory);
    } else {
        snprintf(entry->working_directory, sizeof(entry->working_directory), "%s",
                 session->fallback_working_directory);
    }
    uint32_t rows = term_scrollback_count(session->terminal) + term_rows(session->terminal);
    if (rows != 0) {
        uint32_t start = rows > 80u ? rows - 80u : 0u;
        size_t length = term_logical_copy_text(session->terminal, start, 0, rows - 1u,
                                               (uint16_t)(term_columns(session->terminal) - 1u),
                                               entry->scrollback, sizeof(entry->scrollback) - 1u);
        entry->scrollback_length = length < sizeof(entry->scrollback) ? length : sizeof(entry->scrollback) - 1u;
    }
    g_closed_tabs_head = (g_closed_tabs_head + 1u) % CLOSED_TAB_HISTORY_MAX;
    if (g_closed_tabs_count < CLOSED_TAB_HISTORY_MAX) g_closed_tabs_count++;
}

static bool closed_tab_history_pop(ClosedTabEntry *out)
{
    if (g_closed_tabs_count == 0) return false;
    g_closed_tabs_head = (g_closed_tabs_head + CLOSED_TAB_HISTORY_MAX - 1u) % CLOSED_TAB_HISTORY_MAX;
    *out = g_closed_tabs[g_closed_tabs_head];
    g_closed_tabs[g_closed_tabs_head].present = false;
    g_closed_tabs_count--;
    return true;
}

static void workspace_capture_scrollback(TermTerminal *terminal, WorkspacePaneSnapshot *tab)
{
    uint32_t rows = term_scrollback_count(terminal) + term_rows(terminal);
    if (rows == 0) return;
    uint32_t start = rows > 80u ? rows - 80u : 0u;
    size_t length = term_logical_copy_text(terminal, start, 0, rows - 1u,
                                           (uint16_t)(term_columns(terminal) - 1u),
                                           tab->scrollback, sizeof(tab->scrollback) - 1u);
    tab->scrollback_length = length < sizeof(tab->scrollback) ? length : sizeof(tab->scrollback) - 1u;
}

static void workspace_replay_scrollback(TermTerminal *terminal, const WorkspacePaneSnapshot *tab)
{
    if (terminal == NULL || tab == NULL || tab->scrollback_length == 0) return;
    for (size_t index = 0; index < tab->scrollback_length; index++) {
        uint8_t byte = tab->scrollback[index];
        if (byte == '\n') {
            static const uint8_t newline[] = {'\r', '\n'};
            (void)term_write(terminal, newline, sizeof(newline));
        } else {
            /* the capture side strips control bytes, but the file is not a
               trusted channel — enforce the invariant here too. replaying a
               raw ESC or C0 byte would execute terminal control sequences
               from a tampered session file (the audit's P-3) */
            if (byte < 0x20u || byte == 0x7fu) continue;
            (void)term_write(terminal, &byte, 1);
        }
    }
    if (tab->scrollback[tab->scrollback_length - 1u] != '\n') {
        static const uint8_t newline[] = {'\r', '\n'};
        (void)term_write(terminal, newline, sizeof(newline));
    }
}

/* cross-window tab migration: picker state for choosing the target window */
typedef struct MergePicker {
    bool active;
    unsigned count;
    char sockets[9][256];
    char labels[9][96];
    int hover;
} MergePicker;

static MergePicker g_merge_picker;

static unsigned merge_picker_enumerate(MergePicker *picker, SessionBroker *broker,
                                       const char *self_socket_path)
{
    picker->count = 0;
    const char *self_name = NULL;
    if (self_socket_path != NULL) {
        self_name = strrchr(self_socket_path, '/');
        self_name = self_name != NULL ? self_name + 1 : self_socket_path;
    }
    unsigned found = session_broker_enumerate_windows(broker, self_name,
                                                      picker->sockets, picker->labels, 9u);
    picker->count = found;
    return picker->count;
}

/* serialize a single-pane tab's migratable state (scrollback, title,
   working directory) into a freshly allocated blob */
static size_t serialize_tab_migration(const TerminalSession *session, char **out_blob)
{
    *out_blob = NULL;
    WorkspaceSnapshot migration;
    workspace_snapshot_init(&migration);
    migration.tabs[0].present = true;
    migration.tabs[0].slot = 0;
    migration.panes[0].present = true;
    migration.panes[0].tab_slot = 0;
    migration.panes[0].pane_index = 0;
    char osc7_directory[1024];
    if (term_working_directory_copy(session->terminal, osc7_directory, sizeof(osc7_directory)) != 0) {
        snprintf(migration.panes[0].working_directory, sizeof(migration.panes[0].working_directory),
                 "%s", osc7_directory);
    } else {
        snprintf(migration.panes[0].working_directory, sizeof(migration.panes[0].working_directory),
                 "%s", session->fallback_working_directory);
    }
    workspace_capture_scrollback(session->terminal, &migration.panes[0]);
    snprintf(migration.tabs[0].title, sizeof(migration.tabs[0].title), "%s",
             term_title(session->terminal));
    size_t blob_capacity = 65536u + WORKSPACE_SCROLLBACK_CAPACITY * 2u;
    char *blob = malloc(blob_capacity);
    if (blob == NULL) return 0;
    size_t length = workspace_snapshot_serialize(&migration, blob, blob_capacity);
    if (length == 0) {
        free(blob);
        return 0;
    }
    *out_blob = blob;
    return length;
}

#ifdef NIATEMU_ISOLATED
/* rebuild a migration blob as [IsoHandoffHeader][workspace serialization] —
   the iso target reads pid/dims from the header and may still use the
   snapshot text for the tab title; terminal content itself never serializes */
static char *iso_handoff_wrap(const char *serialized, size_t serialized_length,
                              pid_t child, uint16_t columns, uint16_t rows, size_t *out_length)
{
    if (serialized == NULL || serialized_length == 0) return NULL;
    size_t total = sizeof(IsoHandoffHeader) + serialized_length;
    char *wrapped = malloc(total);
    if (wrapped == NULL) return NULL;
    IsoHandoffHeader *header = (IsoHandoffHeader *)(void *)wrapped;
    memset(header, 0, sizeof(*header));
    memcpy(header->magic, ISO_HANDOFF_MAGIC, 8);
    header->child_pid = (int32_t)child;
    header->columns = columns;
    header->rows = rows;
    memcpy(wrapped + sizeof(IsoHandoffHeader), serialized, serialized_length);
    *out_length = total;
    return wrapped;
}
#endif

/* hand the single-pane tab owning `pane` to the niatemu window listening on
   target_socket: serialize, fd-pass through the session broker, then release
   local ownership on success. the caller decides what happens to this window
   afterwards (exit when it was the last tab, switch to another otherwise). */
static bool migrate_tab_into_socket(TerminalSession sessions[PTY_HUB_MAX_SESSIONS],
                                    TerminalTab tabs[PTY_HUB_MAX_SESSIONS],
                                    int pane, SessionBroker *broker, bool broker_available,
                                    PtyHub *hub, const char *target_socket)
{
    if (pane < 0 || !broker_available || target_socket == NULL || target_socket[0] == '\0') return false;
    int tab_index = sessions[pane].tab_index;
    if (tab_index < 0 || !tabs[tab_index].active || tabs[tab_index].layout.pane_count > 1) return false;
    if (!sessions[pane].active || sessions[pane].pty.master < 0) return false;
    char *state_blob = NULL;
    size_t state_length = serialize_tab_migration(&sessions[pane], &state_blob);
    bool migrated = false;
#ifdef NIATEMU_ISOLATED
    /* iso handoff: the terminal state lives in the parser process, so the
       parser itself migrates — pass its control socket and shm memfd. the
       workspace blob still travels (it carries title/cwd and now the iso
       handoff header) but nothing is replayed on the target */
    int iso_control = -1, iso_shm = -1;
    pid_t iso_child = -1;
    uint16_t iso_cols = 0, iso_rows = 0;
    if (iso_shim_begin_handoff(sessions[pane].terminal, &iso_control, &iso_shm,
                               &iso_child, &iso_cols, &iso_rows)) {
        size_t wrapped_length = 0;
        char *wrapped = iso_handoff_wrap(state_blob, state_length, iso_child, iso_cols, iso_rows, &wrapped_length);
        if (wrapped != NULL) {
            migrated = session_broker_adopt_into_window_iso(broker, target_socket, wrapped, wrapped_length,
                                                            iso_control, iso_shm);
            free(wrapped);
        }
        iso_shim_finish_handoff(sessions[pane].terminal, migrated);
    }
#else
    migrated = state_length != 0 &&
        session_broker_adopt_into_window(broker, target_socket, state_blob, state_length,
                                         sessions[pane].pty.master);
#endif
    free(state_blob);
    if (!migrated) return false;
    terminal_session_release_ownership(&sessions[pane], hub);
    tabs[tab_index].active = false;
    tabs[tab_index].layout.pane_count = 0;
    if (tab_index >= 0 && (unsigned)tab_index < PTY_HUB_MAX_SESSIONS) g_tab_anim_valid[tab_index] = false;
    return true;
}

/* adopt a migrated tab on the target window: the PTY master fd and the
   serialized state memfd arrive through the control server; the shell keeps
   running undisturbed in the source window's original child process */
static bool adopt_migrated_tab(TerminalSession sessions[PTY_HUB_MAX_SESSIONS],
                               TerminalTab tabs[PTY_HUB_MAX_SESSIONS],
                               const TermConfig *config, const UiConfig *ui_config,
                               PtyHub *hub, int master_fd, int state_fd,
                               unsigned *out_slot)
{
    unsigned slot = PTY_HUB_MAX_SESSIONS;
    unsigned tab_slot = PTY_HUB_MAX_SESSIONS;
    for (unsigned index = 0; index < PTY_HUB_MAX_SESSIONS; index++) {
        if (!sessions[index].active && slot == PTY_HUB_MAX_SESSIONS) slot = index;
        if (!tabs[index].active && tab_slot == PTY_HUB_MAX_SESSIONS) tab_slot = index;
    }
    if (slot == PTY_HUB_MAX_SESSIONS || tab_slot == PTY_HUB_MAX_SESSIONS) return false;

    TermError error = TERM_ERROR_NONE;
    TermTerminal *terminal = term_new(config, &error);
    if (terminal == NULL) return false;
    term_set_initial_colors(terminal, ui_config->foreground, ui_config->background,
                            (const uint8_t (*)[3])ui_config->palette);
    term_set_color_scheme_dark(terminal, platform_color_scheme_dark(ui_config));

    char working_directory[1024] = "";
    char title[256] = "";
    bool skip_replay = false;
#ifdef NIATEMU_ISOLATED
    /* the iso handoff blob is [header][snapshot]; the parser kept its own
       state, so the scrollback must not replay (it would duplicate). only
       the title/cwd metadata is worth extracting */
    skip_replay = true;
#endif
    char *serialized = malloc(1u << 20);
    if (serialized != NULL) {
        (void)lseek(state_fd, 0, SEEK_SET);
        ssize_t length = read(state_fd, serialized, (1u << 20) - 1u);
        if (length > 0) {
#ifdef NIATEMU_ISOLATED
            /* skip the fixed handoff header before parsing the snapshot */
            size_t parse_offset = 0;
            if ((size_t)length >= sizeof(IsoHandoffHeader) &&
                memcmp(serialized, ISO_HANDOFF_MAGIC, 8) == 0) {
                parse_offset = sizeof(IsoHandoffHeader);
            }
#endif
            WorkspaceSnapshot snapshot;
            workspace_snapshot_init(&snapshot);
#ifdef NIATEMU_ISOLATED
            bool parsed = length > (ssize_t)parse_offset &&
                workspace_snapshot_parse(&snapshot, serialized + parse_offset, (size_t)length - parse_offset);
#else
            bool parsed = workspace_snapshot_parse(&snapshot, serialized, (size_t)length);
#endif
            if (parsed) {
                for (unsigned scan = 0; scan < WORKSPACE_MAX_PANES; scan++) {
                    if (!snapshot.panes[scan].present) continue;
                    if (!skip_replay) workspace_replay_scrollback(terminal, &snapshot.panes[scan]);
                    if (snapshot.panes[scan].working_directory[0] != '\0') {
                        snprintf(working_directory, sizeof(working_directory), "%s",
                                 snapshot.panes[scan].working_directory);
                    }
                    break;
                }
                for (unsigned scan = 0; scan < WORKSPACE_MAX_TABS; scan++) {
                    if (snapshot.tabs[scan].present && snapshot.tabs[scan].title[0] != '\0') {
                        snprintf(title, sizeof(title), "%s", snapshot.tabs[scan].title);
                        break;
                    }
                }
            }
        }
        free(serialized);
    }

    TerminalSession *session = &sessions[slot];
    memset(session, 0, sizeof(*session));
    session->terminal = terminal;
    session->pty = (PosixPty){.master = master_fd, .child = -1};
#ifdef NIATEMU_ISOLATED
    /* master_fd here is the parser control socket owned by the shim — the
       session must bind to the shim's input bridge and parser pid instead */
    session->pty.master = iso_shim_input_fd(terminal);
    session->pty.child = iso_shim_child_pid(terminal);
    if (session->pty.master < 0) {
        term_free(terminal);
        return false;
    }
#endif
    session->hub_slot = pty_hub_attach(hub, session->pty.master);
    if (session->hub_slot < 0) {
        term_free(terminal);
        return false;
    }
    session->active = true;
    session->tab_index = (int)tab_slot;
    if (working_directory[0] != '\0') {
        snprintf(session->fallback_working_directory,
                 sizeof(session->fallback_working_directory), "%s", working_directory);
    }
    /* zero, not current: in the isolated build the parser starts producing
       output before the ui finishes wiring the session, so initializing
       from current values would permanently skip everything already
       pushed. starting at zero makes the first frame export the entire
       pre-existing scrollback, which is exactly what the persistent
       history semantics want */
    session->ui.previous_scrollback_count = 0;
    session->ui.previous_scrollback_epoch = 0;
    tabs[tab_slot].active = true;
    split_layout_init(&tabs[tab_slot].layout, (int)slot);
    if (tab_slot < PTY_HUB_MAX_SESSIONS) g_tab_anim_valid[tab_slot] = false;
    if (title[0] != '\0') {
        session_restore_title(session, title);
    }
    *out_slot = slot;
    return true;
}


static bool shell_quote_single(const char *input, char *output, size_t capacity)
{
    size_t used = 0;
    if (capacity < 3) return false;
    output[used++] = '\'';
    for (const char *cursor = input; *cursor != '\0'; cursor++) {
        if (*cursor == '\'') {
            if (used + 4u >= capacity) return false;
            memcpy(output + used, "'\"'\"'", 4);
            used += 4u;
        } else {
            if (used + 1u >= capacity) return false;
            output[used++] = *cursor;
        }
    }
    if (used + 2u > capacity) return false;
    output[used++] = '\'';
    output[used] = '\0';
    return true;
}

static void snapshot_fill_window_size(SDL_Window *window, WorkspaceSnapshot *snapshot)
{
    int w = 0;
    int h = 0;
    if (SDL_GetWindowSize(window, &w, &h) && w > 0 && h > 0) {
        snapshot->window_width = (unsigned)w;
        snapshot->window_height = (unsigned)h;
    }
}

static void build_workspace_snapshot(const TerminalSession sessions[PTY_HUB_MAX_SESSIONS],
                                     const TerminalTab tabs[PTY_HUB_MAX_SESSIONS],
                                     unsigned active_index, WorkspaceSnapshot *snapshot)
{
    workspace_snapshot_init(snapshot);
    unsigned output_slot = 0;
    unsigned pane_total = 0;
    unsigned active_tab = active_tab_index(sessions, active_index);
    for (unsigned index = 0; index < PTY_HUB_MAX_SESSIONS; index++) {
        if (!tabs[index].active) continue;
        WorkspaceTabSnapshot *tab = &snapshot->tabs[output_slot];
        tab->present = true;
        tab->slot = output_slot;
        tab->root = tabs[index].layout.root;
        tab->active_node = tabs[index].layout.active_node;
        tab->pane_count = tabs[index].layout.pane_count;
        int pane_indices[PTY_HUB_MAX_SESSIONS];
        for (unsigned init = 0; init < PTY_HUB_MAX_SESSIONS; init++) pane_indices[init] = -1;
        unsigned next_pane_index = 0;
        for (unsigned node_index = 0; node_index < SPLIT_LAYOUT_MAX_NODES; node_index++) {
            const SplitLayoutNode *node = &tabs[index].layout.nodes[node_index];
            if (!node->active) continue;
            int pane_index = -1;
            if (node->pane >= 0) {
                pane_index = (int)next_pane_index;
                pane_indices[node->pane] = (int)next_pane_index;
                next_pane_index++;
            }
            tab->nodes[node_index] = (WorkspaceNodeSnapshot){
                .active = true,
                .vertical = node->vertical,
                .parent = node->parent,
                .first = node->first,
                .second = node->second,
                .pane_index = pane_index,
                .ratio = node->ratio,
            };
        }
        const char *title = NULL;
        for (unsigned session_index = 0; session_index < PTY_HUB_MAX_SESSIONS; session_index++) {
            if (pane_indices[session_index] < 0 || !sessions[session_index].active) continue;
            if (pane_total >= WORKSPACE_MAX_PANES) break;
            WorkspacePaneSnapshot *pane = &snapshot->panes[pane_total];
            pane->present = true;
            pane->tab_slot = output_slot;
            pane->pane_index = (unsigned)pane_indices[session_index];
            char osc7_directory[1024];
            if (term_working_directory_copy(sessions[session_index].terminal, osc7_directory, sizeof(osc7_directory)) != 0) {
                snprintf(pane->working_directory, sizeof(pane->working_directory), "%s", osc7_directory);
            } else {
                snprintf(pane->working_directory, sizeof(pane->working_directory), "%s",
                         sessions[session_index].fallback_working_directory);
            }
            workspace_capture_scrollback(sessions[session_index].terminal, pane);
            if (title == NULL) title = term_title(sessions[session_index].terminal);
            pane_total++;
        }
        if (tabs[index].custom_title[0] != '\0') title = tabs[index].custom_title;
        snprintf(tab->title, sizeof(tab->title), "%s", title != NULL ? title : "");
        if (index == active_tab) snapshot->active_slot = output_slot;
        output_slot++;
    }
    snapshot->tab_count = output_slot;
    snapshot->pane_total = pane_total;
}

static void sync_session_presentation(Presenter *presenter, SDL_Window *window,
                                      TermRenderer *renderer, TermTerminal *terminal,
                                      uint16_t columns, uint16_t rows)
{
    uint8_t palette[256][3];
    uint8_t foreground[3];
    uint8_t background[3];
    uint8_t cursor[3];
    term_copy_palette(terminal, palette);
    term_default_color_rgb(terminal, true, foreground);
    term_default_color_rgb(terminal, false, background);
    term_cursor_color_rgb(terminal, cursor);
    term_renderer_set_color_state(renderer, foreground, background, cursor, (const uint8_t (*)[3])palette);
    if (columns * (uint16_t)term_renderer_cell_width(renderer) != (uint16_t)term_renderer_pixel_width(renderer) ||
        (uint16_t)(rows + 2u) * (uint16_t)term_renderer_cell_height(renderer) != (uint16_t)term_renderer_pixel_height(renderer)) {
        if (term_renderer_resize(renderer, columns, (uint16_t)(rows + 2u)) && !presenter->use_window_surface) {
            SDL_DestroyTexture(presenter->texture);
            presenter->texture = presenter_create_texture(presenter, renderer);
        }
    }
    (void)SDL_SetWindowTitle(window, term_title(terminal));
}

static void control_state_append(char *destination, size_t capacity, size_t *used, const char *text)
{
    size_t length = strlen(text);
    if (*used + length >= capacity) return;
    memcpy(destination + *used, text, length);
    *used += length;
    destination[*used] = '\0';
}

static void control_state_append_hex(char *destination, size_t capacity, size_t *used,
                                     const char *text, size_t maximum_bytes)
{
    static const char digits[] = "0123456789abcdef";
    for (size_t index = 0; index < maximum_bytes && text[index] != '\0'; index++) {
        uint8_t byte = (uint8_t)text[index];
        if (*used + 2u >= capacity) return;
        destination[(*used)++] = digits[byte >> 4];
        destination[(*used)++] = digits[byte & 15u];
    }
    destination[*used] = '\0';
}

static void control_server_publish_tabs(ControlServer *server,
                                        const TerminalSession sessions[PTY_HUB_MAX_SESSIONS],
                                        const TerminalTab tabs[PTY_HUB_MAX_SESSIONS],
                                        unsigned active_index)
{
    char state[CONTROL_STATE_CAPACITY];
    size_t used = 0;
    state[0] = '\0';
    unsigned count = 0;
    unsigned active_tab = active_tab_index(sessions, active_index);
    for (unsigned index = 0; index < PTY_HUB_MAX_SESSIONS; index++) {
        if (tabs[index].active) count++;
    }
    char line[64];
    (void)snprintf(line, sizeof(line), "version 1\ntabs %u %u\n", count, active_tab);
    control_state_append(state, sizeof(state), &used, line);
    for (unsigned index = 0; index < PTY_HUB_MAX_SESSIONS; index++) {
        if (!tabs[index].active) continue;
        int pane = tab_active_pane(tabs, sessions, index);
        if (pane < 0) continue;
        (void)snprintf(line, sizeof(line), "tab %u ", index);
        control_state_append(state, sizeof(state), &used, line);
        control_state_append_hex(state, sizeof(state), &used, term_title(sessions[pane].terminal), 64);
        control_state_append(state, sizeof(state), &used, " ");
        control_state_append_hex(state, sizeof(state), &used, sessions[pane].fallback_working_directory, 96);
        control_state_append(state, sizeof(state), &used, "\n");
    }
    control_server_publish_state(server, state);
}

/* browser-style adaptive tab width: the per-tab title cap shrinks when many
   tabs compete for the strip so every tab stays visible and clickable */
static unsigned g_tab_title_cap = 20u;
/* cell budget for the tab strip (window width minus hamburger), recomputed
   every draw pass. hit-testing reads the same value so layout and clicks
   never disagree, and both clamp the final tab into the budget — the
   adaptive cap estimation undershoots irregular widths, which otherwise
   lets the last tab's close button slide under the hamburger button. */
static unsigned g_tab_avail_cells = 1u;

static unsigned clamp_tab_item_cells(unsigned cell_x, unsigned item_cells)
{
    if (cell_x >= g_tab_avail_cells) return 0;
    if (cell_x + item_cells > g_tab_avail_cells) {
        return g_tab_avail_cells - cell_x;
    }
    return item_cells;
}

static unsigned compute_tab_title_cap(const TerminalTab tabs[PTY_HUB_MAX_SESSIONS], unsigned available_cells)
{
    unsigned count = 0;
    for (unsigned index = 0; index < PTY_HUB_MAX_SESSIONS; index++) {
        if (tabs[index].active) count++;
    }
    if (count == 0) return 20u;
    /* per-tab overhead: marker(2) + up to 2 index digits + ':' + close button
       ' x ' (3) + ellipsis expansion beyond the cap (2) + slack — the estimate
       must never undershoot or the final tab overflows into the menu button */
    unsigned overhead = 12u;
    unsigned budget = available_cells / count;
    if (budget <= overhead + 2u) return 2u;
    unsigned cap = budget - overhead;
    return cap > 20u ? 20u : cap;
}

static const char *tab_display_title(const TerminalTab tabs[PTY_HUB_MAX_SESSIONS],
                                     const TerminalSession sessions[PTY_HUB_MAX_SESSIONS],
                                     unsigned tab_index, int pane)
{
    if (tabs[tab_index].custom_title[0] != '\0') return tabs[tab_index].custom_title;
    const char *title = term_title(sessions[pane].terminal);
    return title[0] != '\0' ? title : "shell";
}

static int format_tab_item(char *destination, size_t capacity, bool active, bool attention,
                           unsigned index, const char *label)
{
    char truncated[24];
    unsigned cap = g_tab_title_cap;
    if (cap > 20u) cap = 20u;
    (void)snprintf(truncated, sizeof(truncated), "%.*s", (int)cap, label);
    if (strlen(label) > cap && cap > 0) {
        size_t len = strlen(truncated);
        if (len + 3u < sizeof(truncated)) memcpy(truncated + (len > 0 ? len - 1u : 0), "\xe2\x80\xa6", 4);
    }
    return snprintf(destination, capacity, "%c%c%u:%.23s x ", active ? '*' : ' ',
                    attention ? '!' : ' ', index + 1u, truncated);
}

/* Move the tab containing from_pane left or right by repeatedly swapping with
   its active neighbour, mirroring the key-driven move semantics. target_step
   positive moves right, negative moves left. */
static void move_tab_steps(TerminalTab tabs[PTY_HUB_MAX_SESSIONS], TerminalSession sessions[PTY_HUB_MAX_SESSIONS],
                           unsigned pane_index, int target_step)
{
    int direction = target_step > 0 ? 1 : -1;
    int steps = target_step > 0 ? target_step : -target_step;
    for (int step = 0; step < steps; step++) {
        unsigned current_tab = active_tab_index(sessions, pane_index);
        bool moved = false;
        for (unsigned offset = 1; offset <= PTY_HUB_MAX_SESSIONS; offset++) {
            unsigned candidate = direction > 0
                ? (current_tab + offset) % PTY_HUB_MAX_SESSIONS
                : (current_tab + PTY_HUB_MAX_SESSIONS - offset) % PTY_HUB_MAX_SESSIONS;
            if (tabs[candidate].active) {
                TerminalTab temporary = tabs[current_tab];
                tabs[current_tab] = tabs[candidate];
                tabs[candidate] = temporary;
                tab_anim_swap(current_tab, candidate);
                /* slot-indexed logical layout is now stale until the next
                   strip render; skip further drag reorder math in the same
                   frame instead of comparing against pre-swap positions */
                g_tab_logical_valid = false;
                reindex_tab_sessions(tabs, sessions);
                moved = true;
                break;
            }
        }
        if (!moved) break;
    }
}

static int tab_bar_hit(const TerminalSession sessions[PTY_HUB_MAX_SESSIONS],
                       const TerminalTab tabs[PTY_HUB_MAX_SESSIONS], unsigned cell_column)
{
    unsigned x = 0;
    unsigned ordinal = 0;
    for (unsigned index = 0; index < PTY_HUB_MAX_SESSIONS; index++) {
        if (!tabs[index].active) continue;
        int pane = tab_active_pane(tabs, sessions, index);
        if (pane < 0) continue;
        char item[72];
        bool attention = false;
        for (unsigned node = 0; node < SPLIT_LAYOUT_MAX_NODES; node++) {
            int leaf_pane = tabs[index].layout.nodes[node].pane;
            if (tabs[index].layout.nodes[node].active && leaf_pane >= 0 &&
                (unsigned)leaf_pane < PTY_HUB_MAX_SESSIONS && sessions[leaf_pane].ui.attention) attention = true;
        }
        int length = format_tab_item(item, sizeof(item), false, attention, ordinal,
                                     tab_display_title(tabs, sessions, index, pane));
        ordinal++;
        if (length <= 0) continue;
        size_t item_length = (size_t)length < sizeof(item) ? (size_t)length : sizeof(item) - 1u;
        item_length = clamp_tab_item_cells(x, (unsigned)item_length);
        if (item_length == 0) break;
        if (cell_column >= x && cell_column < x + item_length) {
            bool on_close = (size_t)(cell_column - x) + 2u >= item_length;
            return on_close ? pane + (int)PTY_HUB_MAX_SESSIONS : pane;
        }
        x += (unsigned)item_length;
    }
    return -1;
}

static void url_hints_scan(TermTerminal *terminal, uint16_t scroll_offset, UrlHintState *state)
{
    memset(state, 0, sizeof(*state));
    state->active = true;
    uint16_t rows = term_rows(terminal);
    uint16_t columns = term_columns(terminal);
    for (uint16_t row = 0; row < rows && state->count < URL_HINT_MAX; row++) {
        for (uint16_t column = 0; column < columns && state->count < URL_HINT_MAX; column++) {
            const TermCell *cell = term_view_cell_at(terminal, row, column, scroll_offset);
            const char *uri = term_cell_hyperlink(terminal, cell);
            if (uri == NULL || uri[0] == '\0') continue;
            bool duplicate = false;
            for (unsigned index = 0; index < state->count; index++) {
                if (strcmp(state->entries[index].uri, uri) == 0) {
                    duplicate = true;
                    break;
                }
            }
            if (duplicate) continue;
            UrlHint *hint = &state->entries[state->count];
            hint->label = (char)('a' + state->count);
            hint->row = row;
            hint->column = column;
            snprintf(hint->uri, sizeof(hint->uri), "%s", uri);
            state->count++;
        }
    }
    /* plaintext URL scan: most programs print bare URLs without OSC8 metadata,
       and users expect hints to work on any visible URL (kitty/foot behavior).
       URLs are ASCII, so a scalar scan per row suffices; wide/non-ASCII
       scalars terminate a candidate. URLs wrapping across rows are not
       detected — the common single-line case is. */
    for (uint16_t row = 0; row < rows && state->count < URL_HINT_MAX; row++) {
        uint16_t column = 0;
        while (column < columns && state->count < URL_HINT_MAX) {
            /* match scheme prefix */
            const char *prefix = NULL;
            for (int p = 0; p < 2; p++) {
                const char *want = p == 0 ? "https://" : "http://";
                size_t plen = strlen(want);
                bool match = column + plen <= columns;
                for (size_t k = 0; k < plen && match; k++) {
                    const TermCell *cell = term_view_cell_at(terminal, row, (uint16_t)(column + k), scroll_offset);
                    if (cell == NULL || cell->scalar != (TermScalar)want[k]) match = false;
                }
                if (match) { prefix = want; break; }
            }
            if (prefix == NULL) { column++; continue; }
            /* extend over URL characters */
            size_t plen = strlen(prefix);
            uint16_t end = (uint16_t)(column + plen);
            while (end < columns) {
                const TermCell *cell = term_view_cell_at(terminal, row, end, scroll_offset);
                if (cell == NULL) break;
                uint32_t s = cell->scalar;
                bool urlish = (s >= 'a' && s <= 'z') || (s >= 'A' && s <= 'Z') ||
                              (s >= '0' && s <= '9') ||
                              s == '-' || s == '.' || s == '_' || s == '~' || s == '/' ||
                              s == '?' || s == '&' || s == '=' || s == '#' || s == '%' ||
                              s == '+' || s == ':' || s == '@';
                if (!urlish) break;
                end++;
            }
            /* trim trailing punctuation that is virtually never part of the
               intended target when followed by whitespace/end */
            while (end > column + plen) {
                const TermCell *cell = term_view_cell_at(terminal, row, (uint16_t)(end - 1), scroll_offset);
                if (cell == NULL) break;
                uint32_t s = cell->scalar;
                if (s != '.' && s != ',' && s != ';' && s != ')' && s != ']' && s != '!') break;
                end--;
            }
            if ((unsigned)(end - column) > plen) {
                char candidate[512];
                size_t length = (size_t)(end - column);
                if (length >= sizeof(candidate)) length = sizeof(candidate) - 1;
                for (size_t k = 0; k < length; k++) {
                    const TermCell *cell = term_view_cell_at(terminal, row, (uint16_t)(column + k), scroll_offset);
                    candidate[k] = (char)(cell != NULL ? cell->scalar & 0x7f : 0x20);
                }
                candidate[length] = '\0';
                bool duplicate = false;
                for (unsigned index = 0; index < state->count; index++) {
                    if (strcmp(state->entries[index].uri, candidate) == 0) {
                        duplicate = true;
                        break;
                    }
                }
                if (!duplicate) {
                    UrlHint *hint = &state->entries[state->count];
                    hint->label = (char)('a' + state->count);
                    hint->row = row;
                    hint->column = column;
                    snprintf(hint->uri, sizeof(hint->uri), "%s", candidate);
                    state->count++;
                }
            }
            column = end > column ? end : (uint16_t)(column + 1);
        }
    }
    if (state->count == 0) state->active = false;
}

/* Floating prompt bar: rounded panel with a soft shadow, an accent-colored
   label on the left and primary-colored message text. Used for the search bar,
   paste/hyperlink confirmations and notification toasts. */
static void draw_prompt_bar(TermRenderer *renderer, int x, int y, int width,
                            const char *label, const char *text, int cell_height)
{
    int height = cell_height + 12;
    int cell_width = term_renderer_cell_width(renderer);
    term_renderer_draw_shadow_box(renderer, x, y, width, height, 8);
    term_renderer_fill_rounded_rect(renderer, x, y, width, height, 8, CHROME_PANEL_BG, 245);
    int text_y = y + 6;
    int cursor_x = x + 14;
    if (label != NULL && label[0] != '\0') {
        term_renderer_draw_text(renderer, cursor_x, text_y, label, CHROME_ACCENT);
        cursor_x += ((int)strlen(label) + 1) * cell_width;
    }
    term_renderer_draw_text(renderer, cursor_x, text_y, text, CHROME_TEXT_PRIMARY);
}

static void draw_confirm_banner(TermRenderer *renderer, int cell_width, int cell_height,
                                const char *label, const char *line)
{
    int content_width = ((int)ui_text_columns(label) + 1 + (int)ui_text_columns(line)) * cell_width;
    int panel_width = content_width + 28;
    int panel_height = cell_height + 12;
    if (panel_width > term_renderer_pixel_width(renderer)) panel_width = term_renderer_pixel_width(renderer);
    int panel_x = (term_renderer_pixel_width(renderer) - panel_width) / 2;
    int panel_y = term_renderer_pixel_height(renderer) / 3;
    term_renderer_draw_shadow_box(renderer, panel_x, panel_y, panel_width, panel_height, 8);
    if (g_chrome.light) {
        term_renderer_fill_rounded_rect(renderer, panel_x, panel_y, panel_width, panel_height, 8,
                                        252, 228, 224, 245);
        term_renderer_draw_text(renderer, panel_x + 14, panel_y + 6, label, 168, 42, 32);
    } else {
        term_renderer_fill_rounded_rect(renderer, panel_x, panel_y, panel_width, panel_height, 8,
                                        64, 38, 34, 245);
        term_renderer_draw_text(renderer, panel_x + 14, panel_y + 6, label, 240, 170, 150);
    }
    int label_width = ((int)ui_text_columns(label) + 1) * cell_width;
    term_renderer_draw_text(renderer, panel_x + 14 + label_width, panel_y + 6, line, CHROME_TEXT_PRIMARY);
}

static void draw_pane_frame(TermRenderer *renderer, TermTerminal *terminal, uint16_t scroll_offset,
                            const SelectionState *selection, const ImeState *ime, const SearchState *search,
                            const HyperlinkPrompt *hyperlink_prompt, const PastePrompt *paste_prompt,
                            const Osc52Prompt *osc52_prompt,
                            const UrlHintState *url_hints, const ViState *vi, const char *notification,
                            int origin_x, int origin_y,
                            bool active_overlays)
{
    if (!term_renderer_draw_scrolled_viewport(renderer, terminal, scroll_offset, origin_x, origin_y)) {
        return;
    }
    if (!active_overlays) return;
    int cell_width = term_renderer_cell_width(renderer);
    int cell_height = term_renderer_cell_height(renderer);
    TermCellPoint cursor = term_cursor(terminal);
    int cursor_pixel_x = origin_x + (int)cursor.column * cell_width;
    int cursor_pixel_y = origin_y + (int)cursor.row * cell_height;
    int pane_width = (int)term_columns(terminal) * cell_width;
    int prompt_y = origin_y + (int)term_rows(terminal) * cell_height - cell_height - 16;
    int prompt_width = pane_width - 16;
    if (prompt_width > 520) prompt_width = 520;
    if (prompt_width < 120) prompt_width = pane_width;
    if (ime != NULL && ime->active && scroll_offset == 0) {
        term_renderer_draw_preedit(renderer, cursor_pixel_x, cursor_pixel_y, ime->text);
    }
    if (search != NULL && search->active) {
        /* the bar must render even with an empty query: the empty state is
           where the user starts typing, and hiding the input field there
           makes the overlay look broken */
        draw_prompt_bar(renderer, origin_x + 8, prompt_y, prompt_width, tr("search"), search->query, cell_height);
    }
    if (ime != NULL && scroll_offset == 0) {
        for (size_t i = 0; i < ime->candidate_count; i++) {
            char line[IME_CANDIDATE_CAPACITY + 4];
            int length = snprintf(line, sizeof(line), "%c%s",
                                  (int)i == ime->selected_candidate ? '>' : ' ', ime->candidates[i]);
            if (length <= 0) continue;
            int row = (int)cursor.row + 1 + (int)i;
            if (row >= term_rows(terminal)) break;
            term_renderer_draw_preedit(renderer, cursor_pixel_x,
                                       origin_y + row * cell_height, line);
        }
    }
    if (hyperlink_prompt != NULL && hyperlink_prompt->active) {
        char line[320];
        int length = snprintf(line, sizeof(line), "%s  [y/N]", hyperlink_prompt->uri);
        if (length > 0) {
            draw_prompt_bar(renderer, origin_x + 8, prompt_y, prompt_width, tr("open link"), line, cell_height);
        }
    }
    if (paste_prompt != NULL && paste_prompt->active) {
        char line[128];
        int length;
        if (paste_prompt->hidden != 0) {
            length = snprintf(line, sizeof(line), "%u lines, %zu KB, %u invisible stripped  [y/N]",
                              paste_prompt->lines, paste_prompt->bytes / 1024u, paste_prompt->hidden);
        } else {
            length = snprintf(line, sizeof(line), "%u lines, %zu KB  [y/N]",
                              paste_prompt->lines, paste_prompt->bytes / 1024u);
        }
        if (length > 0) {
            draw_prompt_bar(renderer, origin_x + 8, prompt_y, prompt_width, tr("paste"), line, cell_height);
        }
    }
    if (osc52_prompt != NULL && osc52_prompt->active) {
        char line[128];
        size_t length = osc52_prompt->text != NULL ? strlen(osc52_prompt->text) : 0;
        int written = snprintf(line, sizeof(line), "osc52 clipboard write, %zu bytes  [y/N]", length);
        if (written > 0) {
            draw_prompt_bar(renderer, origin_x + 8, prompt_y, prompt_width, tr("clipboard"), line, cell_height);
        }
    }
    if (url_hints != NULL && url_hints->active) {
        for (unsigned index = 0; index < url_hints->count; index++) {
            char label[2] = {url_hints->entries[index].label, '\0'};
            int badge_x = origin_x + (int)url_hints->entries[index].column * cell_width - 2;
            int badge_y = origin_y + (int)url_hints->entries[index].row * cell_height - 1;
            term_renderer_fill_rounded_rect(renderer, badge_x, badge_y,
                                            cell_width + 5, cell_height + 2, 4,
                                            CHROME_ACCENT, 235);
            term_renderer_draw_text(renderer, badge_x + 3, badge_y + 1, label, CHROME_ACCENT_TEXT);
        }
    }
    if (notification != NULL && notification[0] != '\0') {
        char line[280];
        int length = snprintf(line, sizeof(line), "%s", notification);
        if (length > 0) {
            int toast_width = length * cell_width + 28;
            if (toast_width > prompt_width) toast_width = prompt_width;
            int toast_x = origin_x + pane_width - toast_width - 12;
            if (toast_x < origin_x + 8) toast_x = origin_x + 8;
            draw_prompt_bar(renderer, toast_x, prompt_y, toast_width, NULL, line, cell_height);
        }
    }
    if (vi != NULL && vi->active) {
        uint32_t scrollback = term_scrollback_count(terminal);
        uint32_t top = scrollback - scroll_offset;
        if (vi->row >= top && vi->row < top + term_rows(terminal)) {
            int x = origin_x + (int)vi->column * cell_width;
            int y = origin_y + (int)(vi->row - top) * cell_height;
            term_renderer_blend_rect(renderer, x, y, cell_width, cell_height, 220, 180, 40, 90);
        }
    }
    (void)selection;
    (void)search;
}

static void draw_pane_selection_overlays(TermRenderer *renderer, TermTerminal *terminal,
                                         const SelectionState *selection, const SearchState *search,
                                         uint16_t scroll_offset, int origin_x, int origin_y)
{
    render_selection_overlay(renderer, terminal, selection, scroll_offset, origin_x, origin_y);
    render_search_overlay(renderer, terminal, search, scroll_offset, origin_x, origin_y);
}

/* Shared action-menu renderer used by both the hamburger dropdown and the
   right-click context menu: rounded panel, shadow, section separators, accent
   hover, right-aligned keybinding hints, item-based scrolling when the panel
   is clamped by the window height. */
static void draw_action_menu(TermRenderer *renderer, const UiConfig *ui_config,
                             int menu_x, int menu_y, int menu_width, int panel_height,
                             unsigned scroll, int hover, int cell_width, int cell_height)
{
    term_renderer_draw_shadow_box(renderer, menu_x, menu_y, menu_width, panel_height, 10);
    term_renderer_fill_rounded_rect(renderer, menu_x, menu_y, menu_width, panel_height, 10,
                                    CHROME_PANEL_BG, 255);
    for (unsigned index = scroll; index < HAMBURGER_COUNT; index++) {
        int visible_y = menu_visible_item_offset(index, scroll, panel_height);
        if (visible_y < 0) break;
        int item_y = menu_y + visible_y;
        if (HAMBURGER_ITEMS[index].label == NULL) {
            int line_y = item_y + HAMBURGER_SEPARATOR_HEIGHT / 2;
            term_renderer_blend_rect(renderer, menu_x + 12, line_y, menu_width - 24, 1, CHROME_SEPARATOR, 255);
            continue;
        }
        bool hovered = (int)index == hover;
        if (hovered) {
            term_renderer_fill_rounded_rect(renderer, menu_x + 5, item_y + 1,
                                            menu_width - 10, HAMBURGER_ITEM_HEIGHT - 2, 6,
                                            CHROME_ACCENT, 255);
        }
        int text_x = menu_x + 5 + HAMBURGER_ITEM_HPADDING;
        int text_y = item_y + (HAMBURGER_ITEM_HEIGHT - cell_height) / 2;
        char keyhint[32];
        hamburger_format_key(ui_config, HAMBURGER_ITEMS[index].action, keyhint, sizeof(keyhint));
        int hint_width = keyhint[0] != '\0' ? (int)strlen(keyhint) * cell_width : 0;
        int available = menu_width - 2 * HAMBURGER_ITEM_HPADDING - hint_width - 18;
        char label[96];
        (void)snprintf(label, sizeof(label), "%s", tr(HAMBURGER_ITEMS[index].label));
        unsigned label_cols = ui_text_columns(label);
        if ((int)label_cols * cell_width > available) {
            int max_cols = available / cell_width - 2;
            if (max_cols < 4) max_cols = 4;
            if ((int)label_cols > max_cols) {
                size_t keep = ui_utf8_truncate_columns(label, (unsigned)max_cols);
                label[keep] = '\0';
                size_t len = strlen(label);
                if (len + 4 < sizeof(label)) memcpy(label + len, "\xe2\x80\xa6", 4);
            }
        }
        if (hovered) {
            term_renderer_draw_text(renderer, text_x, text_y, label, CHROME_ACCENT_TEXT);
        } else {
            term_renderer_draw_text(renderer, text_x, text_y, label, CHROME_TEXT_PRIMARY);
        }
        if (keyhint[0] != '\0') {
            if (hovered) {
                term_renderer_draw_text(renderer, menu_x + menu_width - HAMBURGER_ITEM_HPADDING - hint_width - 5,
                                        text_y, keyhint, CHROME_ACCENT_TEXT);
            } else {
                term_renderer_draw_text(renderer, menu_x + menu_width - HAMBURGER_ITEM_HPADDING - hint_width - 5,
                                        text_y, keyhint, CHROME_TEXT_SECONDARY);
            }
        }
    }
    if (scroll > 0) {
        term_renderer_draw_text(renderer, menu_x + menu_width - 18, menu_y + 1, "\xe2\x96\xb2",
                                CHROME_TEXT_SECONDARY);
    }
    if (menu_more_below(scroll, panel_height)) {
        term_renderer_draw_text(renderer, menu_x + menu_width - 18,
                                menu_y + panel_height - cell_height - 2, "\xe2\x96\xbc",
                                CHROME_TEXT_SECONDARY);
    }
}

#include <sys/mman.h>
#include <time.h>

#define FB_PAGE_SIZE 4096u
/* grace period before a page is released. must comfortably exceed any
   window-manager or server-side delay in consuming pushed frames: a push is
   only ever issued for pages written this frame, so a page not written for
   the whole grace period has not been read by anyone for at least that
   long either. four seconds is far beyond any realistic compositor stall,
   and it doubles as hysteresis so active scrolling never yo-yos pages. */
#define FB_FREE_AGE_MS 4000u
/* guard zones at the start and end of the surface memory cover the tab
   strip, padding strips and the bottom remainder: chrome overlays blend
   over them without a terminal-state rewrite underneath, so they are
   never released. small fixed cost (256 KiB worst case at any width). */
#define FB_GUARD_SCANLINES 128u

static uint32_t fb_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}

static void fb_reclaim_scan(Presenter *presenter, uint32_t now, unsigned pitch)
{
    if (presenter->fb_stamps == NULL || pitch == 0) return;
    /* scan at most twice per second — madvise batches are rare events */
    if (now - presenter->fb_last_scan < 500u) return;
    presenter->fb_last_scan = now;
    size_t guard_lo = (size_t)FB_GUARD_SCANLINES * pitch;
    size_t guard_hi = presenter->fb_size > guard_lo ? presenter->fb_size - guard_lo : 0;
    unsigned index = 0;
    while (index < presenter->fb_pages) {
        uint32_t stamp = presenter->fb_stamps[index];
        if (stamp == 0 || now - stamp < FB_FREE_AGE_MS) {
            index++;
            continue;
        }
        unsigned end = index;
        while (end + 1 < presenter->fb_pages &&
               presenter->fb_stamps[end + 1] != 0 &&
               now - presenter->fb_stamps[end + 1] >= FB_FREE_AGE_MS) {
            end++;
        }
        size_t start_byte = (size_t)index * FB_PAGE_SIZE;
        size_t end_byte = (size_t)(end + 1) * FB_PAGE_SIZE;
        /* clamp the range out of the guard zones; give up the batch if
           nothing usable remains */
        if (start_byte < guard_lo) start_byte = guard_lo;
        if (end_byte > guard_hi) end_byte = guard_hi;
        if (end_byte > start_byte + FB_PAGE_SIZE - 1 && end_byte - start_byte >= FB_PAGE_SIZE) {
            size_t aligned_start = (start_byte + FB_PAGE_SIZE - 1) & ~(size_t)(FB_PAGE_SIZE - 1);
            size_t aligned_end = end_byte & ~(size_t)(FB_PAGE_SIZE - 1);
            if (aligned_end > aligned_start) {
                (void)madvise(presenter->fb_base + aligned_start,
                              aligned_end - aligned_start, MADV_DONTNEED);
                for (size_t page = aligned_start / FB_PAGE_SIZE;
                     page < aligned_end / FB_PAGE_SIZE && page < presenter->fb_pages; page++) {
                    presenter->fb_stamps[page] = 0;
                }
            }
        }
        index = end + 1;
    }
}

static void fb_reclaim_track(Presenter *presenter, uint8_t *base, size_t size, uint32_t now)
{
    if (base != presenter->fb_base || size != presenter->fb_size) {
        free(presenter->fb_stamps);
        presenter->fb_pages = (unsigned)(size / FB_PAGE_SIZE);
        presenter->fb_stamps = calloc(presenter->fb_pages > 0 ? presenter->fb_pages : 1, sizeof(uint32_t));
        presenter->fb_base = base;
        presenter->fb_size = size;
        if (presenter->fb_stamps != NULL) {
            for (unsigned i = 0; i < presenter->fb_pages; i++) {
                presenter->fb_stamps[i] = now;
            }
        }
    }
}

static void fb_reclaim_stamp_rects(Presenter *presenter, const int32_t *xywh, unsigned count,
                                   unsigned pitch, uint32_t now)
{
    if (presenter->fb_stamps == NULL || pitch == 0) return;
    for (unsigned i = 0; i < count; i++) {
        /* narrow vertical strips — pane borders, the cursor bar, scroll
           indicators — touch a few pixels per scanline but, because a page
           spans less than a scanline at wide pitches, their byte ranges
           scatter across a large share of all pages. stamping all of those
           pages would keep the whole surface warm forever. correctness does
           not depend on their freshness: chrome strips are either opaque
           (alpha-255 blending is write-only in effect) or live inside the
           guard zones, and terminal glyphs are always preceded by OP_SRC
           fills. only wide rects represent real row content worth keeping
           resident. */
        if (xywh[i * 4 + 2] < 32) {
            continue;
        }
        int64_t y0 = xywh[i * 4 + 1];
        int64_t y1 = y0 + xywh[i * 4 + 3];
        if (y0 < 0) y0 = 0;
        size_t first = (size_t)y0 * pitch / FB_PAGE_SIZE;
        size_t last = ((size_t)y1 * pitch + FB_PAGE_SIZE - 1) / FB_PAGE_SIZE;
        if (last > presenter->fb_pages) last = presenter->fb_pages;
        for (size_t page = first; page < last; page++) {
            presenter->fb_stamps[page] = now;
        }
    }
}

static bool present_frame(Presenter *presenter, TermRenderer *renderer)
{
    if (presenter->use_window_surface) {
        SDL_Surface *window_surface = SDL_GetWindowSurface(presenter->window);
        if (window_surface == NULL) {
            return false;
        }
        if (presenter->direct_surface) {
            /* rendering already landed in the surface memory; only the
               sub-cell remainder fill and the update remain */
            const uint32_t *px = term_renderer_pixels(renderer);
            uint32_t v = px[0];
            int rw = (int)term_renderer_pixel_width(renderer);
            int rh = (int)term_renderer_pixel_height(renderer);
            if (window_surface->w > rw) {
                SDL_Rect strip = {rw, 0, window_surface->w - rw, window_surface->h};
                (void)SDL_FillSurfaceRect(window_surface, &strip,
                                          SDL_MapSurfaceRGB(window_surface, (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v));
            }
            if (window_surface->h > rh) {
                SDL_Rect strip = {0, rh, rw, window_surface->h - rh};
                (void)SDL_FillSurfaceRect(window_surface, &strip,
                                          SDL_MapSurfaceRGB(window_surface, (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v));
            }
            /* damage-only presentation: the renderer records every write in
               surface coordinates; push exactly those rectangles instead of
               the whole window. unchanged frames push nothing at all. beyond
               the obvious bandwidth saving this is what makes the surface
               memory reclaimable later: untouched pages are never read by
               the server either. the remainder strips only change with the
               background color, which always comes with a full redraw, so
               they need no separate tracking */
            unsigned damage_count = term_renderer_damage_count(renderer);
            if (damage_count == 0) {
                return true;
            }
            if (damage_count <= 64) {
                int32_t xywh[64 * 4];
                term_renderer_damage_snapshot(renderer, xywh, 64);
                SDL_Rect rects[64];
                unsigned full_coverage = 0;
                for (unsigned i = 0; i < damage_count; i++) {
                    rects[i].x = xywh[i * 4 + 0];
                    rects[i].y = xywh[i * 4 + 1];
                    rects[i].w = xywh[i * 4 + 2];
                    rects[i].h = xywh[i * 4 + 3];
                    if (rects[i].x <= 0 && rects[i].y <= 0 &&
                        rects[i].x + rects[i].w >= rw && rects[i].y + rects[i].h >= rh) {
                        full_coverage = 1;
                    }
                }
                bool updated;
                if (full_coverage) {
                    updated = SDL_UpdateWindowSurface(presenter->window);
                } else {
                    updated = SDL_UpdateWindowSurfaceRects(presenter->window, rects, (int)damage_count);
                }
                if (updated) {
                    term_renderer_damage_clear(renderer);
                    uint32_t now = fb_now_ms();
                    fb_reclaim_track(presenter, window_surface->pixels,
                                     (size_t)window_surface->pitch * (size_t)window_surface->h, now);
                    fb_reclaim_stamp_rects(presenter, xywh, damage_count,
                                           (unsigned)window_surface->pitch, now);
                    fb_reclaim_scan(presenter, now, (unsigned)window_surface->pitch);
                }
                return updated;
            }
            bool updated = SDL_UpdateWindowSurface(presenter->window);
            if (updated) {
                term_renderer_damage_clear(renderer);
                uint32_t now = fb_now_ms();
                fb_reclaim_track(presenter, window_surface->pixels,
                                 (size_t)window_surface->pitch * (size_t)window_surface->h, now);
                /* full push: every page was written (or rewritten) this frame */
                int32_t full_xywh[4] = {0, 0, rw, rh};
                fb_reclaim_stamp_rects(presenter, full_xywh, 1, (unsigned)window_surface->pitch, now);
                fb_reclaim_scan(presenter, now, (unsigned)window_surface->pitch);
            }
            return updated;
        }
        SDL_Surface *source = SDL_CreateSurfaceFrom(term_renderer_pixel_width(renderer),
                                                    term_renderer_pixel_height(renderer),
                                                    SDL_PIXELFORMAT_ARGB8888,
                                                    term_renderer_pixels(renderer),
                                                    (int)term_renderer_pitch(renderer));
        if (source == NULL) {
            return false;
        }
        bool copied = SDL_BlitSurface(source, NULL, window_surface, NULL);
        /* fill the sub-cell remainder strip at the right/bottom window edge
         * with the terminal background so no uninitialized black shows */
        int rw = (int)term_renderer_pixel_width(renderer);
        int rh = (int)term_renderer_pixel_height(renderer);
        if (copied && (window_surface->w > rw || window_surface->h > rh)) {
            const uint32_t *px = term_renderer_pixels(renderer);
            uint32_t v = px[0];
            SDL_Color bg = {(uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v, 255};
            if (window_surface->w > rw) {
                SDL_Rect strip = {rw, 0, window_surface->w - rw, window_surface->h};
                (void)SDL_FillSurfaceRect(window_surface, &strip,
                                          SDL_MapSurfaceRGB(window_surface, bg.r, bg.g, bg.b));
            }
            if (window_surface->h > rh) {
                SDL_Rect strip = {0, rh, rw, window_surface->h - rh};
                (void)SDL_FillSurfaceRect(window_surface, &strip,
                                          SDL_MapSurfaceRGB(window_surface, bg.r, bg.g, bg.b));
            }
        }
        SDL_DestroySurface(source);
        bool updated = copied && SDL_UpdateWindowSurface(presenter->window);
        return updated;
    }

    if (presenter->renderer == NULL || presenter->texture == NULL) {
        return false;
    }
    if (!SDL_UpdateTexture(presenter->texture, NULL,
                           term_renderer_pixels(renderer),
                           (int)term_renderer_pitch(renderer))) {
        return false;
    }
    if (!SDL_RenderClear(presenter->renderer) ||
        !SDL_RenderTexture(presenter->renderer, presenter->texture, NULL, NULL)) {
        return false;
    }
    return SDL_RenderPresent(presenter->renderer);
}

/* bind the renderer's target straight into the SDL window surface memory
   when the format and geometry allow it (zero-copy direct presentation).
   returns true when the renderer now owns the direct binding */
static bool presenter_bind_window_surface(SDL_Window *window, Presenter *presenter, TermRenderer *renderer)
{
    SDL_Surface *bind_surface = window != NULL ? SDL_GetWindowSurface(window) : NULL;
    bool direct = false;
    if (bind_surface != NULL &&
        (bind_surface->format == SDL_PIXELFORMAT_ARGB8888 ||
         bind_surface->format == SDL_PIXELFORMAT_XRGB8888) &&
        bind_surface->w >= term_renderer_pixel_width(renderer) &&
        bind_surface->h >= term_renderer_pixel_height(renderer) &&
        bind_surface->pitch >= term_renderer_pixel_width(renderer) * 4) {
        direct = term_renderer_set_external_pixels(renderer, bind_surface->pixels,
                                                   (size_t)bind_surface->pitch);
    }
    if (!direct) {
        (void)term_renderer_set_external_pixels(renderer, NULL, 0);
    }
    presenter->direct_surface = direct;
    return direct;
}

static bool present(Presenter *presenter, TermRenderer *renderer,
                    TerminalSession sessions[PTY_HUB_MAX_SESSIONS],
                    TerminalTab tabs[PTY_HUB_MAX_SESSIONS], unsigned active_index,
                    uint16_t content_columns, uint16_t content_rows,
                    uint16_t scroll_offset, const SelectionState *selection, const ImeState *ime,
                    const SearchState *search, const HyperlinkPrompt *hyperlink_prompt,
                    const PastePrompt *paste_prompt, const Osc52Prompt *osc52_prompt, const UrlHintState *url_hints, const ViState *vi,
                    const char *notification, bool bell_flash,
                    const UnicodeInputState *unicode_input, const ContextMenu *context_menu,
                    const SettingsOverlay *settings, const UiConfig *ui_config,
                    const HamburgerMenu *hamburger, const TabRenameState *tab_rename)
{
    if (presenter->use_window_surface) {
        /* zero-copy presentation: bind the pixman renderer straight into the
           window surface memory. validated every frame because window resizes
           recreate the surface; a format or size mismatch falls back to the
           private framebuffer plus blit path in present_frame */
        (void)presenter_bind_window_surface(presenter->window, presenter, renderer);
    }
    if (ui_config != NULL) ui_chrome_update(ui_config);
    unsigned tab_index = active_tab_index(sessions, active_index);
    TerminalTab *tab = &tabs[tab_index];
    SplitLayoutRect rects[SPLIT_LAYOUT_MAX_PANES];
    unsigned count = split_layout_rects(&tab->layout, content_columns, content_rows, rects, SPLIT_LAYOUT_MAX_PANES);
    int cell_width = term_renderer_cell_width(renderer);
    int cell_height = term_renderer_cell_height(renderer);
    /* The tab strip occupies the top pixel row band of one cell height;
       all terminal content is shifted down by it. */
    /* the strip is taller than one text cell: browser-class click targets
     * need more than a single 17px line, and the pill visuals need vertical
     * padding to not look cramped. keep one definition — every hit test and
     * layout consumer derives from the renderer query below. */
    int strip_h = cell_height + cell_height / 2;
    g_strip_height_px = strip_h;
    TermTerminal *active_terminal = sessions[active_index].terminal;
    uint8_t background[3];
    term_default_color_rgb(active_terminal, false, background);
    bool overlay_state_active =
        (settings != NULL && settings->active) ||
        (hamburger != NULL && hamburger->active) ||
        (search != NULL && search->active) ||
        (paste_prompt != NULL && paste_prompt->active) ||
        (osc52_prompt != NULL && osc52_prompt->active) ||
        (hyperlink_prompt != NULL && hyperlink_prompt->active) ||
        (url_hints != NULL && url_hints->active) ||
        (unicode_input != NULL && unicode_input->active) ||
        (context_menu != NULL && context_menu->active) ||
        (tab_rename != NULL && tab_rename->active) ||
        (vi != NULL && vi->active) || bell_flash ||
        notification != NULL;
    static bool overlay_was_active;
    /* the selection highlight is composited over cached rows. it is not part
       of overlay_state_active (which repaints everything every frame while
       active), but a changed selection must repaint once so the previous
       blend is erased; unchanged rows keep their existing blend. */
    uint64_t selection_key = selection_overlay_key(selection, scroll_offset, active_index);
    static uint64_t selection_key_was;
    bool selection_changed = selection_key != selection_key_was;
    selection_key_was = selection_key;
    /* background clear, reduced to the regions row rendering never covers:
       the strip band at the top and the padding strips. clearing the whole
       window here (the previous behavior) makes every frame a full-window
       damage — it defeats damage-tracked presentation and the framebuffer
       reclaimer entirely. grid pixels need no clearing: unchanged rows
       already hold correct content, changed rows repaint every pixel with
       OP_SRC fills, and overlay-closing transitions invalidate explicitly.
       transient chrome (scroll position, progress bar) lives in the padding
       and strip zones or over the grid — the latter is always paired with
       invalidating content changes. */
    {
        int clear_w = term_renderer_pixel_width(renderer);
        int clear_h = term_renderer_pixel_height(renderer);
        /* the clear bands must cover exactly the non-grid pixels: the strip
           plus the per-side padding. the grid starts at (g_pad_x,
           strip_h + g_pad_y) — a band wider than the padding eats into the
           outermost cells every frame, erasing glyph edges of any row that
           is not redrawn this frame (which is most rows — that is the point
           of damage-tracked presentation). an earlier revision doubled the
           per-side padding here and clipped every first-column glyph. */
        int pad_x = (int)g_pad_x;
        int pad_y = (int)g_pad_y;
        int grid_bottom = strip_h + pad_y + (int)content_rows * cell_height;
        if (grid_bottom > clear_h) grid_bottom = clear_h;
        term_renderer_blend_chrome(renderer, 0, 0, clear_w, strip_h + pad_y,
                                   background[0], background[1], background[2], 255);
        /* the side bands span the full height but are narrow, and narrow
           writes are excluded from page re-stamping (see the reclaimer), so
           this costs a few thin strips of damage per frame without starving
           the reclaim of interior pages. */
        term_renderer_blend_chrome(renderer, 0, grid_bottom, clear_w, clear_h - grid_bottom,
                                   background[0], background[1], background[2], 255);
        term_renderer_blend_chrome(renderer, 0, 0, pad_x, clear_h,
                                   background[0], background[1], background[2], 255);
        term_renderer_blend_chrome(renderer, clear_w - pad_x, 0, pad_x, clear_h,
                                   background[0], background[1], background[2], 255);
    }
    for (unsigned index = 0; index < count; index++) {
        if (rects[index].column + rects[index].columns < content_columns) {
            term_renderer_blend_rect(renderer,
                                     (int)(rects[index].column + rects[index].columns) * cell_width + (int)g_pad_x,
                                     (int)rects[index].row * cell_height + (int)g_pad_y + strip_h,
                                     cell_width, (int)rects[index].rows * cell_height,
                                     CHROME_STRIP_BORDER, 255);
        }
        if (rects[index].row + rects[index].rows < content_rows) {
            term_renderer_blend_rect(renderer,
                                     (int)rects[index].column * cell_width + (int)g_pad_x,
                                     (int)(rects[index].row + rects[index].rows) * cell_height + (int)g_pad_y + strip_h,
                                     (int)rects[index].columns * cell_width, cell_height,
                                     CHROME_STRIP_BORDER, 255);
        }
    }
    /* surface memory of unchanged rows may have been reclaimed (zeroed) by
       the reclaimer in present_frame. overlay compositing alpha-blends over
       whatever is in the surface, so the rows beneath must be rewritten
       first — their content is authoritative in the terminal state and the
       rewrite repopulates the memory before any blend reads it. the overlay
       state is already final at frame start (events are processed before
       rendering), so this covers the opening frame as well, not just the
       frames after. closing transitions invalidate once more so residue
       pixels are erased. multi-pane layouts dim inactive panes over the
       grid every frame, which is only correct over freshly rewritten rows. */
    /* the floating drag pill is overlay compositing over the grid too: it
       alpha-blends over whatever the surface holds and moves every frame,
       so each frame must rewrite the rows beneath before the pill lands —
       without this the pill smears a trail of fragments across the content
       area during tear-off drags. one extra frame after the drag ends (the
       _was flag) erases the last position */
    bool drag_pill_over_grid = g_tab_drag_active_pane >= 0 &&
                               (g_tab_drag_mouse_y > (float)strip_h + 4.0f ||
                                g_tab_drag_mouse_y < -4.0f);
    static bool drag_pill_was_over_grid;
    if (overlay_state_active || overlay_was_active || count > 1 ||
        drag_pill_over_grid || drag_pill_was_over_grid || selection_changed) {
        term_renderer_invalidate(renderer);
    }
    overlay_was_active = overlay_state_active;
    drag_pill_was_over_grid = drag_pill_over_grid;

    for (unsigned index = 0; index < count; index++) {
        int pane = rects[index].pane;
        if (pane < 0 || (unsigned)pane >= PTY_HUB_MAX_SESSIONS || !sessions[pane].active) continue;
        int origin_x = (int)rects[index].column * cell_width + (int)g_pad_x;
        int origin_y = (int)rects[index].row * cell_height + (int)g_pad_y + strip_h;
        bool is_active = (unsigned)pane == active_index;
        draw_pane_frame(renderer, sessions[pane].terminal,
                        sessions[pane].ui.scroll_offset,
                        selection, ime, search, hyperlink_prompt, paste_prompt, osc52_prompt, url_hints, vi,
                        is_active ? notification : NULL,
                        origin_x, origin_y, is_active);
        if (!is_active) {
            unsigned dim = g_dim_alpha;
            if (dim > 0) {
                /* fade toward the theme's light direction: black wash on dark
                   themes, white wash on light themes — black-dimming a light
                   pane reads as inversion, not de-emphasis */
                uint8_t wash = g_chrome.light ? 255 : 0;
                term_renderer_blend_rect(renderer, origin_x, origin_y,
                                         (int)rects[index].columns * cell_width,
                                         (int)rects[index].rows * cell_height,
                                         wash, wash, wash, (uint8_t)dim);
            }
        }
        TermTerminal *pane_terminal = sessions[pane].terminal;
        if (term_screen(pane_terminal) == TERM_SCREEN_NORMAL) {
            uint16_t pane_scroll = sessions[pane].ui.scroll_offset;
            size_t placement_count = term_image_placement_count(pane_terminal);
            for (size_t image_index = 0; image_index < placement_count; image_index++) {
                TermImagePlacementInfo info;
                if (!term_image_placement_at(pane_terminal, image_index, &info) || info.span_pending) continue;
                PlatformImage *image = platform_image_find(pane_terminal, info.image_id);
                if (image == NULL || image->rgba == NULL) continue;
                int32_t base = (int32_t)term_scrollback_count(pane_terminal) - (int32_t)pane_scroll;
                int32_t screen_row = (int32_t)info.logical_row - base;
                int32_t end_row = screen_row + (int32_t)info.rows_span;
                if (end_row <= 0 || screen_row >= (int32_t)term_rows(pane_terminal)) continue;
                int dest_x = origin_x + (int)info.column * cell_width;
                int dest_y = origin_y + (int)screen_row * cell_height;
                term_renderer_draw_image(renderer, image->rgba, image->width, image->height,
                                         dest_x, dest_y,
                                         (int)info.cols_span * cell_width,
                                         (int)info.rows_span * cell_height);
            }
        }
        if (is_active) {
            draw_pane_selection_overlays(renderer, sessions[pane].terminal, selection, search, scroll_offset,
                                         origin_x, origin_y);
        }
        if (term_screen(pane_terminal) == TERM_SCREEN_NORMAL) {
            uint32_t scrollback = term_scrollback_count(pane_terminal);
            if (scrollback > 0) {
                uint16_t visible_rows = term_rows(pane_terminal);
                int pane_pixel_height = (int)rects[index].rows * cell_height;
                int bar_width = 4;
                int track_x = origin_x + (int)rects[index].columns * cell_width - bar_width - 1;
                double fraction = (double)visible_rows / ((double)scrollback + (double)visible_rows);
                int thumb_height = (int)(fraction * pane_pixel_height);
                if (thumb_height < cell_height / 2) thumb_height = cell_height / 2;
                if (thumb_height > pane_pixel_height) thumb_height = pane_pixel_height;
                uint32_t bottom_scroll = scrollback - (uint32_t)(is_active ? scroll_offset : 0);
                double position = (double)bottom_scroll / (double)scrollback;
                int thumb_y = origin_y + (int)(position * (double)(pane_pixel_height - thumb_height));
                term_renderer_blend_rect(renderer, track_x, origin_y, bar_width, pane_pixel_height,
                                         255, 255, 255, 16);
                term_renderer_blend_rect(renderer, track_x, thumb_y, bar_width, thumb_height,
                                         140, 148, 168, 170);
            }
        }
    }
    if (unicode_input != NULL && unicode_input->active) {
        char line[24];
        (void)snprintf(line, sizeof(line), "U+%0*X", (int)unicode_input->digits, unicode_input->value);
        int width = (int)strlen(line) * term_renderer_cell_width(renderer) + 28;
        int row = (int)(content_rows + 1u) * cell_height - cell_height - 20;
        draw_prompt_bar(renderer, 12, row, width, NULL, line, cell_height);
    }
    if (tab_rename != NULL && tab_rename->active) {
        char line[96];
        (void)snprintf(line, sizeof(line), "rename tab: %s", tab_rename->buffer);
        int width = (int)strlen(line) * term_renderer_cell_width(renderer) + 28;
        int minimum = 24 * term_renderer_cell_width(renderer) + 28;
        if (width < minimum) width = minimum;
        int row = (int)(content_rows + 1u) * cell_height - cell_height - 20;
        draw_prompt_bar(renderer, 12, row, width, NULL, line, cell_height);
    }
    unsigned progress_state = term_progress_state(active_terminal);
    if (progress_state != 0) {
        int width = term_renderer_pixel_width(renderer);
        int bar_height = cell_height / 4;
        if (bar_height < 3) bar_height = 3;
        int bar_y = term_renderer_pixel_height(renderer) - bar_height;
        unsigned progress_value = term_progress_value(active_terminal);
        uint8_t red = 92, green = 138, blue = 200;
        if (progress_state == 2) {
            red = 210; green = 60; blue = 60;
        } else if (progress_state == 4) {
            red = 210; green = 180; blue = 60;
        }
        int filled = width;
        if (progress_state != 3) {
            filled = (int)((uint64_t)width * progress_value / 100u);
        }
        term_renderer_blend_rect(renderer, 0, bar_y, width, bar_height, CHROME_STRIP_BG, 200);
        term_renderer_blend_rect(renderer, 0, bar_y, filled, bar_height,
                                 red, green, blue, progress_state == 3 ? 150 : 255);
    }
    if (bell_flash) {
        /* subtle edge flash: a fullscreen white washout for a routine empty-
         * line backspace is disproportionately hostile; a thin bright frame
         * stays noticeable without punishing the eyes */
        int fw = term_renderer_pixel_width(renderer);
        int fh = term_renderer_pixel_height(renderer);
        /* faint full-window wash makes the event unmissable, while the
           accent frame carries the actual localization — still far below
           the hostile full-white flash classic terminals use */
        term_renderer_blend_rect(renderer, 0, 0, fw, fh, CHROME_ACCENT, 36);
        int bt = term_renderer_cell_height(renderer) / 3;
        if (bt < 5) bt = 5;
        term_renderer_blend_rect(renderer, 0, 0, fw, bt, CHROME_ACCENT, 190);
        term_renderer_blend_rect(renderer, 0, fh - bt, fw, bt, CHROME_ACCENT, 190);
        term_renderer_blend_rect(renderer, 0, 0, bt, fh, CHROME_ACCENT, 190);
        term_renderer_blend_rect(renderer, fw - bt, 0, bt, fh, CHROME_ACCENT, 190);
    }
    if (sessions[active_index].ui.close_confirm.active) {
        draw_confirm_banner(renderer, cell_width, cell_height,
                            tr("close terminal?"), tr("a process is still running  [y/N]"));
    }
    if (sessions[active_index].ui.erase_confirm.active) {
        draw_confirm_banner(renderer, cell_width, cell_height,
                            tr("erase all data?"), tr("logs, sessions and history  [y/N]"));
    }
    if (g_merge_picker.active) {
        unsigned picker_count = g_merge_picker.count;
        int max_label = 24;
        for (unsigned index = 0; index < picker_count; index++) {
            int length = (int)strlen(g_merge_picker.labels[index]);
            if (length > max_label) max_label = length;
        }
        int panel_width = (max_label + 6) * cell_width + 28;
        int panel_height = (int)picker_count * cell_height + 20;
        if (panel_width > term_renderer_pixel_width(renderer)) panel_width = term_renderer_pixel_width(renderer);
        int panel_x = (term_renderer_pixel_width(renderer) - panel_width) / 2;
        int panel_y = term_renderer_pixel_height(renderer) / 3;
        term_renderer_draw_shadow_box(renderer, panel_x, panel_y, panel_width, panel_height, 8);
        term_renderer_fill_rounded_rect(renderer, panel_x, panel_y, panel_width, panel_height, 8,
                                        CHROME_PANEL_BG, 245);
        for (unsigned index = 0; index < picker_count; index++) {
            char line[128];
            snprintf(line, sizeof(line), "%u  %s", index + 1u, g_merge_picker.labels[index]);
            term_renderer_draw_text(renderer, panel_x + 14, panel_y + 10 + (int)index * cell_height,
                                    line, CHROME_TEXT_PRIMARY);
        }
    }
    if (context_menu != NULL && context_menu->active) {
        int menu_x = 0;
        int menu_y = 0;
        int menu_width = 0;
        int row_height = 0;
        context_menu_geometry(context_menu, cell_width, cell_height,
                              term_renderer_pixel_width(renderer), term_renderer_pixel_height(renderer),
                              &menu_x, &menu_y, &menu_width, &row_height);
        (void)row_height;
        int natural = hamburger_panel_height();
        int avail = term_renderer_pixel_height(renderer) - menu_y - 4;
        int panel_height = natural < avail ? natural : avail;
        if (panel_height > HAMBURGER_PANEL_PADDING * 2) {
            draw_action_menu(renderer, ui_config, menu_x, menu_y, menu_width, panel_height,
                             context_menu->scroll, context_menu->hover, cell_width, cell_height);
        }
    }
    /* Modern GUI tab strip: pixel-rendered pills replace the plain text tab bar.
       Cell-based x positions deliberately match format_tab_item so existing click,
       close-button and drag-reorder hit-testing stays valid. */
    {
        int strip_y = 0;
        int strip_w = term_renderer_pixel_width(renderer);
        g_strip_width_px = strip_w;
        g_last_window_pixel_height = term_renderer_pixel_height(renderer);
        g_last_cell_width = cell_width;
        term_renderer_blend_rect(renderer, 0, strip_y, strip_w, strip_h, CHROME_STRIP_BG, 255);
        term_renderer_blend_rect(renderer, 0, strip_y + strip_h - 1, strip_w, 1, CHROME_STRIP_BORDER, 255);
        if (g_strip_drop_highlight) {
            /* drop-target feedback: another window is dragging a tab over our
               strip. a translucent accent wash plus a solid accent underline
               reads as "release will merge here" without hiding the tabs */
            term_renderer_blend_rect(renderer, 0, strip_y, strip_w, strip_h, CHROME_ACCENT, 28);
            term_renderer_blend_rect(renderer, 0, strip_y + strip_h - 3, strip_w, 3, CHROME_ACCENT, 200);
        }
        unsigned strip_cells = (unsigned)(strip_w / cell_width);
        unsigned reserved = HAMBURGER_BUTTON_CELLS + PLUS_BUTTON_CELLS + WINBTN_CELLS * WINBTN_COUNT;
        unsigned avail_cells = strip_cells > reserved ? strip_cells - reserved : 1u;
        g_tab_title_cap = compute_tab_title_cap(tabs, avail_cells);
        g_tab_avail_cells = avail_cells;
        unsigned active_tab = active_tab_index(sessions, active_index);
        uint64_t anim_now = SDL_GetTicksNS();
        g_tab_anim_in_progress = false;
        unsigned cell_x = 0;
        unsigned ordinal = 0;
        bool pill_valid = false;
        int pill_x = 0;
        int pill_w = 0;
        char pill_label[52] = {0};
        for (unsigned index = 0; index < PTY_HUB_MAX_SESSIONS; index++) {
            if (!tabs[index].active) continue;
            int pane = tab_active_pane(tabs, sessions, index);
            if (pane < 0) continue;
            char item[72];
            bool attention = false;
            for (unsigned node = 0; node < SPLIT_LAYOUT_MAX_NODES; node++) {
                int leaf_pane = tabs[index].layout.nodes[node].pane;
                if (tabs[index].layout.nodes[node].active && leaf_pane >= 0 &&
                    (unsigned)leaf_pane < PTY_HUB_MAX_SESSIONS && sessions[leaf_pane].ui.attention) attention = true;
            }
            int length = format_tab_item(item, sizeof(item), false, attention, ordinal,
                                         tab_display_title(tabs, sessions, index, pane));
            ordinal++;
            if (length <= 0) continue;
            unsigned item_cells = (unsigned)length < sizeof(item) ? (unsigned)length : (unsigned)sizeof(item) - 1u;
            item_cells = clamp_tab_item_cells(cell_x, item_cells);
            if (item_cells == 0) break;
            int target_px = (int)cell_x * cell_width;
            int pw = (int)item_cells * cell_width;
            g_tab_logical_x[index] = target_px;
            g_tab_logical_w[index] = pw;
            g_tab_logical_valid = true;
            /* slide animation: the visual position eases toward the logical
               one. ~35% per frame converges in a handful of frames — fast
               enough to feel responsive, slow enough to read as motion */
            /* time-based easing: a fixed per-frame factor moves at
               different speeds depending on how often frames happen to be
               produced, which is what made reordering look janky. instead
               converge with a time constant (~150ms to settle, matching
               the hci guidance used for the settings panel) measured
               against the monotonic frame clock */
            float vis_x;
            if (!g_tab_anim_valid[index]) {
                vis_x = (float)target_px;
                g_tab_anim_valid[index] = true;
            } else {
                float delta = (float)target_px - g_tab_anim_x[index];
                if (delta < 0.5f && delta > -0.5f) {
                    vis_x = (float)target_px;
                } else {
                    /* dt is measured against the PREVIOUS frame's clock
                       (g_tab_anim_clock_ns is updated once per present at
                       the end of the strip pass). it used to be reset to
                       "now" right before this loop, so dt was always ~1ms
                       and the exponential approach advanced ~2% per frame:
                       a reorder kept redrawing for hundreds of frames
                       instead of settling in ~150ms. clamp to one 60hz
                       frame's worth so an idle gap cannot teleport the pill */
                    float dt = (float)(anim_now - g_tab_anim_clock_ns) / 1000000.0f;
                    if (dt < 1.0f) dt = 1.0f;
                    if (dt > 34.0f) dt = 34.0f;
                    /* exponential approach: fraction covered this frame is
                       1 - exp(-dt/tau) with tau ~ 45ms — settles in ~150ms
                       regardless of the frame rate */
                    float cover = 1.0f - expf(-dt / 45.0f);
                    vis_x = g_tab_anim_x[index] + delta * cover;
                    g_tab_anim_in_progress = true;
                }
            }
            g_tab_anim_x[index] = vis_x;
            int px = (int)vis_x;
            bool dragged = pane == g_tab_drag_active_pane;
            bool is_active = index == active_tab;
            if (!dragged) {
            /* opaque tab-coloured backing: while tabs slide past each other
               their texts would otherwise overprint into an unreadable mess.
               the backing is the strip colour so static tabs look unchanged,
               but an overlapping neighbour cleanly occludes what is beneath */
            term_renderer_fill_rounded_rect(renderer, px + 1, strip_y + 1, pw - 2, strip_h - 2, 5,
                                            CHROME_STRIP_BG, 255);
            if (is_active) {
                term_renderer_fill_rounded_rect(renderer, px + 1, strip_y + 2, pw - 2, strip_h - 1, 5,
                                                CHROME_TAB_ACTIVE_BG, 255);
                term_renderer_blend_rect(renderer, px + 4, strip_y + strip_h - 2, pw - 8, 2,
                                         CHROME_ACCENT, 255);
            } else if ((int)index == g_tab_hover) {
                term_renderer_fill_rounded_rect(renderer, px + 1, strip_y + 2, pw - 2, strip_h - 1, 5,
                                                CHROME_TAB_HOVER_BG, 255);
            }
            }
            int text_y = strip_y + 1;
            int text_x = px + cell_width;
            if (attention) {
                term_renderer_fill_rounded_rect(renderer, px + 3, strip_y + strip_h / 2 - 2, 5, 5, 2,
                                                230, 160, 60, 255);
            }
            char tab_label[52];
            (void)snprintf(tab_label, sizeof(tab_label), "%u:%.20s", ordinal,
                           tab_display_title(tabs, sessions, index, pane));
            unsigned max_chars = item_cells > 5u ? item_cells - 5u : 2u;
            if (strlen(tab_label) > max_chars) {
                tab_label[max_chars] = '\0';
            }
            if (!dragged) {
            if (is_active) {
                term_renderer_draw_text(renderer, text_x, text_y, tab_label, CHROME_TAB_TEXT_ACTIVE);
                term_renderer_draw_text(renderer, px + pw - cell_width * 2, text_y, "\xc3\x97", CHROME_CLOSE_ACTIVE);
            } else {
                term_renderer_draw_text(renderer, text_x, text_y, tab_label, CHROME_TAB_TEXT_DIM);
                term_renderer_draw_text(renderer, px + pw - cell_width * 2, text_y, "\xc3\x97", CHROME_CLOSE_DIM);
            }
            } else {
                /* floating drag pill: remember what to draw and render it
                   after the loop — drawing it here lets the tabs that come
                   later in index order paint over the pill, which clipped
                   the label mid-drag */
                pill_valid = true;
                pill_x = (int)g_tab_drag_pill_x;
                pill_w = pw;
                (void)snprintf(pill_label, sizeof(pill_label), "%s", tab_label);
            }
            cell_x += item_cells;
        }
        if (pill_valid) {
            int fx = pill_x;
            int fy = strip_y - 2;
            if (g_tab_drag_mouse_y > (float)(strip_y + strip_h) + 4.0f || g_tab_drag_mouse_y < -4.0f) {
                fy = (int)g_tab_drag_mouse_y - strip_h / 2;
            }
            int pw = pill_w;
            term_renderer_draw_shadow_box(renderer, fx, fy, pw, strip_h + 2, 6);
            term_renderer_fill_rounded_rect(renderer, fx + 1, fy + 2, pw - 2, strip_h - 1, 5,
                                            CHROME_TAB_ACTIVE_BG, 255);
            term_renderer_blend_rect(renderer, fx + 4, fy + strip_h - 2, pw - 8, 2,
                                     CHROME_ACCENT, 255);
            if (g_dock_target_valid) {
                /* dock feedback: a bright accent frame around the pill tells
                   the user the drop will merge into the window underneath
                   rather than tear off — the one piece of state chrome
                   conveys with a thumbnail preview */
                int border = 2;
                term_renderer_blend_rect(renderer, fx, fy + 2, pw, border, CHROME_ACCENT, 255);
                term_renderer_blend_rect(renderer, fx, fy + strip_h, pw, border, CHROME_ACCENT, 255);
                term_renderer_blend_rect(renderer, fx, fy + 2, border, strip_h, CHROME_ACCENT, 255);
                term_renderer_blend_rect(renderer, fx + pw - border, fy + 2, border, strip_h, CHROME_ACCENT, 255);
            }
            term_renderer_draw_text(renderer, fx + cell_width, strip_y + 2, pill_label, CHROME_TAB_TEXT_ACTIVE);
        }
        g_plus_button_cell = cell_x;
        g_tab_anim_clock_ns = anim_now;
    }
    /* New-tab '+' button immediately after the last tab — the chrome/firefox
       placement users expect — instead of pinned at the far right end. the
       cell position is published so click hit-testing uses the same origin. */
    int tab_row_y = 0;
    {
        int plus_x = (int)g_plus_button_cell * cell_width;
        int plus_w = (int)PLUS_BUTTON_CELLS * cell_width;
        term_renderer_fill_rounded_rect(renderer, plus_x + 3, tab_row_y + 2,
                                        plus_w - 6, cell_height - 2, 5,
                                        CHROME_TAB_HOVER_BG, 255);
        /* resolution-independent plus icon: two bars scaled to cell metrics,
           bright enough to read at a glance */
        int bar_len = cell_height * 3 / 5;
        int bar_thick = cell_height / 8;
        if (bar_thick < 2) bar_thick = 2;
        int cx = plus_x + plus_w / 2;
        int cy = tab_row_y + cell_height / 2;
        term_renderer_blend_rect(renderer, cx - bar_len / 2, cy - bar_thick / 2,
                                 bar_len, bar_thick, CHROME_ICON, 255);
        term_renderer_blend_rect(renderer, cx - bar_thick / 2, cy - bar_len / 2,
                                 bar_thick, bar_len, CHROME_ICON, 255);
    }
    /* Hamburger button left of the window controls on the top tab strip. */
    int button_x = term_renderer_pixel_width(renderer) -
                   (int)(HAMBURGER_BUTTON_CELLS + WINBTN_CELLS * WINBTN_COUNT) * cell_width;
    bool button_hot = hamburger != NULL && hamburger->active;
    /* vertically centered on the full strip height — matching the window
       controls beside it. centering on cell_height instead left the
       button floating high inside the taller strip */
    int strip_hh = strip_h - 5;
    int button_y = tab_row_y + (strip_h - strip_hh) / 2 + 1;
    term_renderer_fill_rounded_rect(renderer, button_x + 3, button_y,
                                    (int)HAMBURGER_BUTTON_CELLS * cell_width - 6, strip_hh, 5,
                                    button_hot ? g_chrome.tab_active_bg[0] : g_chrome.tab_hover_bg[0],
                                    button_hot ? g_chrome.tab_active_bg[1] : g_chrome.tab_hover_bg[1],
                                    button_hot ? g_chrome.tab_active_bg[2] : g_chrome.tab_hover_bg[2], 255);
    /* resolution-independent hamburger icon: three bars scaled to the cell
       metrics so the affordance stays visible at large font sizes */
    {
        /* same height and vertical center as the window-control glyphs
           (strip_h/2 around the strip middle) so the hamburger reads as
           one of the controls rather than a smaller, floating mark */
        int icon_w = cell_width * 2;
        int icon_h = strip_h / 2;
        if (icon_h < 9) icon_h = 9;
        int bar_h = icon_h / 5;
        if (bar_h < 2) bar_h = 2;
        int gap = (icon_h - 3 * bar_h) / 2;
        int icon_x = button_x + ((int)HAMBURGER_BUTTON_CELLS * cell_width - icon_w) / 2;
        int icon_y = tab_row_y + (strip_h - icon_h) / 2;
        uint8_t ir = g_chrome.icon[0], ig = g_chrome.icon[1], ib = g_chrome.icon[2];
        for (int bar = 0; bar < 3; bar++) {
            term_renderer_fill_rounded_rect(renderer, icon_x, icon_y + bar * (bar_h + gap),
                                            icon_w, bar_h, bar_h / 2, ir, ig, ib, 255);
        }
    }
    /* window controls: minimize / maximize / close at the very right end.
       simple geometric glyphs at cell scale; close turns red under the
       pointer, the one convention users rely on for confirmation-free
       targeting */
    {
        int strip_w2 = term_renderer_pixel_width(renderer);
        for (unsigned which = 0; which < WINBTN_COUNT; which++) {
            int bx = winbtn_x(strip_w2, cell_width, which);
            int bw = (int)WINBTN_CELLS * cell_width;
            bool hot = g_winbtn_hover == (int)which;
            if (hot) {
                if (which == WINBTN_CLOSE) {
                    term_renderer_fill_rounded_rect(renderer, bx + 2, tab_row_y + 3, bw - 4,
                                                    strip_h - 5, 5, 200, 74, 68, 255);
                } else {
                    /* the tab-hover tint is only ~4% off the strip
                       background — invisible as feedback. window controls
                       get a materially lighter/darker wash plus a glyph
                       brightening so the hover state is unmissable */
                    uint8_t hr = g_chrome.tab_hover_bg[0], hg = g_chrome.tab_hover_bg[1],
                            hb = g_chrome.tab_hover_bg[2];
                    int shift = g_chrome.light ? -26 : 26;
                    int sr2 = hr + shift, sg2 = hg + shift, sb2 = hb + shift;
                    if (sr2 < 0) sr2 = 0;
                    if (sr2 > 255) sr2 = 255;
                    if (sg2 < 0) sg2 = 0;
                    if (sg2 > 255) sg2 = 255;
                    if (sb2 < 0) sb2 = 0;
                    if (sb2 > 255) sb2 = 255;
                    term_renderer_fill_rounded_rect(renderer, bx + 2, tab_row_y + 3, bw - 4,
                                                    strip_h - 5, 5, (uint8_t)sr2, (uint8_t)sg2, (uint8_t)sb2, 255);
                }
            }
            uint8_t cr = g_chrome.icon[0], cg = g_chrome.icon[1], cb = g_chrome.icon[2];
            if (hot && which == WINBTN_CLOSE) { cr = 255; cg = 240; cb = 238; }
            else if (hot) {
                cr = g_chrome.text_primary[0]; cg = g_chrome.text_primary[1]; cb = g_chrome.text_primary[2];
            }
            /* geometry is centered in the full strip height, not the text
               cell height — the strip is 1.5 cells tall and centering on
               cell_height left the glyphs floating in the upper two
               thirds. glyph size is half the strip height so the controls
               read as first-class buttons rather than faint marks */
            int cx = bx + bw / 2;
            int cy = tab_row_y + strip_h / 2;
            int s = strip_h / 2;
            if (s < 8) s = 8;
            int thick = strip_h / 10;
            if (thick < 2) thick = 2;
            if (which == WINBTN_MIN) {
                term_renderer_blend_rect(renderer, cx - s / 2, cy + s / 3, s, thick, cr, cg, cb, 255);
            } else if (which == WINBTN_MAX) {
                int x0 = cx - s / 2;
                int y0 = cy - s / 2;
                term_renderer_blend_rect(renderer, x0, y0, s, thick, cr, cg, cb, 255);
                term_renderer_blend_rect(renderer, x0, y0 + s - thick, s, thick, cr, cg, cb, 255);
                term_renderer_blend_rect(renderer, x0, y0, thick, s, cr, cg, cb, 255);
                term_renderer_blend_rect(renderer, x0 + s - thick, y0, thick, s, cr, cg, cb, 255);
            } else {
                /* close glyph: two diagonal strokes with the same weight as
                   the other controls. a text multiply sign renders at text
                   size — visibly smaller and thinner than its neighbors,
                   and its ink depends on the ui font's glyph coverage */
                int x0 = cx - s / 2;
                int y0 = cy - s / 2;
                for (int i = 0; i < s; i++) {
                    term_renderer_blend_rect(renderer, x0 + i, y0 + i, thick, thick, cr, cg, cb, 255);
                    term_renderer_blend_rect(renderer, x0 + s - thick - i, y0 + i, thick, thick, cr, cg, cb, 255);
                }
            }
        }
    }
    if (hamburger != NULL && hamburger->active) {
        int menu_x = 0, menu_y = 0, menu_width = 0;
        hamburger_menu_geometry(ui_config, cell_width, cell_height,
                                term_renderer_pixel_width(renderer), content_rows,
                                &menu_x, &menu_y, &menu_width);
        int natural = hamburger_panel_height();
        int avail = term_renderer_pixel_height(renderer) - menu_y - 6;
        int panel_height = natural < avail ? natural : avail;
        if (panel_height > HAMBURGER_PANEL_PADDING * 2) {
            draw_action_menu(renderer, ui_config, menu_x, menu_y, menu_width, panel_height,
                             hamburger->scroll, hamburger->hover, cell_width, cell_height);
        }
    }
    if (settings == NULL || !settings->active) {
        g_settings_was_active = false;
        g_popup_expanded_was = -1;
    }
    if (settings != NULL && settings->active && ui_config != NULL) {
        if (!g_settings_was_active) {
            g_settings_opened_ms = SDL_GetTicks();
        }
        g_settings_was_active = true;
        if (settings->expanded != g_popup_expanded_was) {
            if (settings->expanded >= 0 && g_popup_expanded_was < 0) g_popup_opened_ms = SDL_GetTicks();
            g_popup_expanded_was = settings->expanded;
        }
        float panel_t = anim_ease_out(g_settings_opened_ms, UI_ANIM_PANEL_MS);
        int menu_width = 420;
        int row_height = 26;
        int header_height = 40;
        int total_height = header_height + (int)SETTINGS_COUNT * row_height + 10;
        if (menu_width > term_renderer_pixel_width(renderer)) menu_width = term_renderer_pixel_width(renderer);
        int menu_x = (term_renderer_pixel_width(renderer) - menu_width) / 2;
        int menu_y = (term_renderer_pixel_height(renderer) - total_height) / 2;
        if (menu_x < 0) menu_x = 0;
        if (menu_y < 0) menu_y = 0;
        /* entry motion: the panel settles downward a few pixels — instant
           appearance reads as visual noise, instant disappearance does not */
        menu_y += (int)((1.0f - panel_t) * -10.0f);
        /* theme-adaptive surface colors */
        uint8_t pr, pg, pb, tr_, tg, tb;
        ui_themed_panel_colors(ui_config, &pr, &pg, &pb, &tr_, &tg, &tb);
        term_renderer_draw_shadow_box(renderer, menu_x, menu_y, menu_width, total_height, 12);
        term_renderer_fill_rounded_rect(renderer, menu_x, menu_y, menu_width, total_height, 12,
                                        pr, pg, pb, 255);
        term_renderer_draw_text(renderer, menu_x + 18, menu_y + 10, tr("Settings"), CHROME_TEXT_PRIMARY);
        term_renderer_draw_text(renderer, menu_x + menu_width - 200, menu_y + 10,
                                tr("arrows + enter, esc closes"), CHROME_TEXT_SECONDARY);
        term_renderer_blend_rect(renderer, menu_x + 14, menu_y + header_height - 6, menu_width - 28, 1,
                                 CHROME_SEPARATOR, 255);
        for (unsigned index = 0; index < SETTINGS_COUNT; index++) {
            int row_y = menu_y + header_height + (int)index * row_height;
            bool selected = index == settings->selected;
            if (selected) {
                term_renderer_fill_rounded_rect(renderer, menu_x + 6, row_y + 1,
                                                menu_width - 12, row_height - 2, 6,
                                                CHROME_ACCENT, 255);
            }
            int text_y = row_y + (row_height - cell_height) / 2;
            if (selected) {
                term_renderer_draw_text(renderer, menu_x + 20, text_y, tr(SETTINGS_LABELS[index]),
                                        CHROME_ACCENT_TEXT);
            } else {
                term_renderer_draw_text(renderer, menu_x + 20, text_y, tr(SETTINGS_LABELS[index]),
                                        CHROME_TEXT_PRIMARY);
            }
            char raw_value[64];
            settings_format_value(ui_config, index, raw_value, sizeof(raw_value));
            const char *value = tr(raw_value);
            int value_width = (int)strlen(value) * cell_width;
            uint8_t vr, vg, vb;
            if (selected) {
                vr = g_chrome.accent_text[0]; vg = g_chrome.accent_text[1]; vb = g_chrome.accent_text[2];
            } else if (strcmp(value, "enabled") == 0) {
                if (g_chrome.light) { vr = 36; vg = 118; vb = 58; }
                else { vr = 150; vg = 176; vb = 126; }
            } else if (strcmp(value, "disabled") == 0) {
                vr = g_chrome.text_secondary[0]; vg = g_chrome.text_secondary[1]; vb = g_chrome.text_secondary[2];
            } else {
                vr = g_chrome.text_primary[0]; vg = g_chrome.text_primary[1]; vb = g_chrome.text_primary[2];
            }
            if (settings_entry_choice_count(index) == 0) {
                /* numeric entries: explicit −/+ steppers at the row's right
                   end. plain row clicks only ever cycle forward, which made
                   decreasing a value impossible by mouse alone */
                /* "− value +" with the buttons spread apart and the
                   number sandwiched between them: adjacent glyphs were
                   impossible to target individually by mouse */
                /* fixed anchors independent of the value's width: minus is
                   a constant distance left of plus, the value centers in
                   the gap. the click handler reproduces the same split
                   positionally, so hit-testing can never disagree with
                   what is drawn */
                int plus_x = menu_x + menu_width - 12 - cell_width;
                int minus_x = plus_x - 2 * cell_width - 32;
                int value_x = minus_x + cell_width + (plus_x - (minus_x + cell_width) - value_width) / 2;
                uint8_t sr = g_chrome.text_secondary[0], sg = g_chrome.text_secondary[1],
                        sb = g_chrome.text_secondary[2];
                if (selected) {
                    sr = g_chrome.accent_text[0]; sg = g_chrome.accent_text[1]; sb = g_chrome.accent_text[2];
                }
                term_renderer_draw_text(renderer, value_x, text_y, value, vr, vg, vb);
                term_renderer_draw_text(renderer, minus_x, text_y, "\xe2\x88\x92", sr, sg, sb);
                term_renderer_draw_text(renderer, plus_x, text_y, "+", sr, sg, sb);
            } else {
                term_renderer_draw_text(renderer, menu_x + menu_width - value_width - 20, text_y, value,
                                        vr, vg, vb);
            }
            /* expandable entries carry a disclosure marker */
            if (settings_entry_choice_count(index) != 0) {
                bool open = settings->expanded == (int)index;
                if (selected) {
                    term_renderer_draw_text(renderer, menu_x + 6, text_y, open ? "\xe2\x96\xbe" : "\xe2\x96\xb8",
                                            CHROME_ACCENT_TEXT);
                } else {
                    term_renderer_draw_text(renderer, menu_x + 6, text_y, open ? "\xe2\x96\xbe" : "\xe2\x96\xb8",
                                            CHROME_TEXT_SECONDARY);
                }
            }
        }
        /* expanded choice list: Haiku-style popup anchored at the entry row */
        if (settings->expanded >= 0 && settings->expanded < (int)SETTINGS_COUNT &&
            settings_entry_choice_count((unsigned)settings->expanded) != 0) {
            unsigned choice_count = settings_entry_choice_count((unsigned)settings->expanded);
            int list_row_h = 24;
            int list_x = 0;
            int list_y = 0;
            int list_w = 0;
            int list_h = 0;
            settings_popup_geometry(term_renderer_pixel_width(renderer), term_renderer_pixel_height(renderer),
                                    menu_x, menu_y, menu_width, header_height, row_height, total_height,
                                    settings->expanded, choice_count, &list_x, &list_y, &list_w, &list_h);
            float popup_t = anim_ease_out(g_popup_opened_ms, UI_ANIM_POPUP_MS);
            list_x -= (int)((1.0f - popup_t) * 8.0f);
            term_renderer_draw_shadow_box(renderer, list_x, list_y, list_w, list_h, 8);
            term_renderer_fill_rounded_rect(renderer, list_x, list_y, list_w, list_h, 8,
                                            pr + 10 < 255 ? (uint8_t)(pr + 10) : 255,
                                            pg + 10 < 255 ? (uint8_t)(pg + 10) : 255,
                                            pb + 10 < 255 ? (uint8_t)(pb + 10) : 255, 255);
            int current = settings_entry_current_choice(ui_config, (unsigned)settings->expanded);
            for (unsigned ci = 0; ci < choice_count; ci++) {
                int item_y = list_y + 4 + (int)ci * list_row_h;
                bool hovered = settings->expanded_hover == ci;
                bool is_current = (int)ci == current;
                if (hovered) {
                    term_renderer_fill_rounded_rect(renderer, list_x + 4, item_y,
                                                    list_w - 8, list_row_h - 2, 5, CHROME_ACCENT, 255);
                }
                char choice_label[64];
                settings_entry_choice_label((unsigned)settings->expanded, ci, choice_label, sizeof(choice_label));
                int text_y2 = item_y + (list_row_h - cell_height) / 2;
                if (hovered) {
                    term_renderer_draw_text(renderer, list_x + 14, text_y2, tr(choice_label),
                                            CHROME_ACCENT_TEXT);
                } else {
                    term_renderer_draw_text(renderer, list_x + 14, text_y2, tr(choice_label),
                                            CHROME_TEXT_PRIMARY);
                }
                if (is_current) {
                    if (hovered) {
                        term_renderer_draw_text(renderer, list_x + list_w - 30, text_y2, "\xe2\x97\x8f",
                                                CHROME_ACCENT_TEXT);
                    } else {
                        term_renderer_draw_text(renderer, list_x + list_w - 30, text_y2, "\xe2\x97\x8f",
                                                CHROME_ACCENT);
                    }
                }
            }
        }
    }
    return present_frame(presenter, renderer);
}

static uint32_t blink_event_type = 0;

static Uint32 blink_timer_callback(void *userdata, SDL_TimerID timer_id, Uint32 interval)
{
    (void)userdata;
    (void)timer_id;
    if (blink_event_type != 0) {
        SDL_Event event;
        SDL_zero(event);
        event.type = blink_event_type;
        (void)SDL_PushEvent(&event);
    }
    return interval;
}

/* device-pixel ratio of the window: fonts rasterize at font_size*scale so
   text stays crisp on high-density displays instead of being upscaled.
   measured after window creation and re-measured on scale-change events. */
static float g_font_scale = 1.0f;

/* client-side decoration hit-test: empty strip areas drag the window,
   window edges resize it, everything interactive (tabs, buttons, content)
   falls through to normal mouse handling. coordinates arrive in logical
   units; the strip layout is in device pixels, so convert by the scale */
static SDL_HitTestResult niatemu_hit_test(SDL_Window *win, const SDL_Point *area, void *data)
{
    (void)win;
    (void)data;
    float scale = g_font_scale;
    int x = (int)((float)area->x * scale);
    int y = (int)((float)area->y * scale);
    int w = g_strip_width_px;
    int h = g_last_window_pixel_height;
    if (w <= 0 || h <= 0) return SDL_HITTEST_NORMAL;
    int border = (int)(6.0f * scale);
    bool left = x < border;
    bool right = x >= w - border;
    bool top = y < border;
    bool bottom = y >= h - border;
    if (top && left) return SDL_HITTEST_RESIZE_TOPLEFT;
    if (top && right) return SDL_HITTEST_RESIZE_TOPRIGHT;
    if (bottom && left) return SDL_HITTEST_RESIZE_BOTTOMLEFT;
    if (bottom && right) return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
    if (left) return SDL_HITTEST_RESIZE_LEFT;
    if (right) return SDL_HITTEST_RESIZE_RIGHT;
    if (top) return SDL_HITTEST_RESIZE_TOP;
    if (bottom) return SDL_HITTEST_RESIZE_BOTTOM;
    int strip_h = g_strip_height_px;
    if (y < strip_h) {
        int cell_w = g_last_cell_width > 0 ? g_last_cell_width : 1;
        int hamburger_x = w - (int)(HAMBURGER_BUTTON_CELLS + WINBTN_CELLS * WINBTN_COUNT) * cell_w;
        int plus_end = (int)(g_plus_button_cell + PLUS_BUTTON_CELLS) * cell_w;
        if (x >= plus_end && x < hamburger_x) return SDL_HITTEST_DRAGGABLE;
    }
    return SDL_HITTEST_NORMAL;
}

static float measure_window_scale(SDL_Window *window)
{
    int logical_w = 0;
    int logical_h = 0;
    int pixel_w = 0;
    int pixel_h = 0;
    SDL_GetWindowSize(window, &logical_w, &logical_h);
    if (!SDL_GetWindowSizeInPixels(window, &pixel_w, &pixel_h)) return 1.0f;
    if (logical_w <= 0 || pixel_w <= 0) return 1.0f;
    float scale = (float)pixel_w / (float)logical_w;
    if (scale < 0.5f || scale > 4.0f) return 1.0f;
    return scale;
}

static void renderer_config_from_ui(const UiConfig *ui_config, TermRendererConfig *renderer_config)
{
    *renderer_config = (TermRendererConfig){
        .font_scale = g_font_scale,
        .lazy_fonts = g_lazy_fonts,
        .minimum_contrast_x10 = ui_config->minimum_contrast_x10,
        .padding_x = ui_config->window_padding_x,
        .padding_y = ui_config->window_padding_y,
        .font_size = ui_config->font_size,
        .font_family = "",
        .ligatures = ui_config->ligatures,
        .foreground = {ui_config->foreground[0], ui_config->foreground[1], ui_config->foreground[2]},
        .background = {ui_config->background[0], ui_config->background[1], ui_config->background[2]},
    };
    snprintf(renderer_config->font_family, sizeof(renderer_config->font_family), "%s", ui_config->font_family);
    memcpy(renderer_config->palette, ui_config->palette, sizeof(renderer_config->palette));
}

static bool apply_font_size(SDL_Window *window, Presenter *presenter, TermRenderer **renderer_slot,
                            UiConfig *ui_config, TerminalSession sessions[PTY_HUB_MAX_SESSIONS],
                            TerminalTab tabs[PTY_HUB_MAX_SESSIONS],
                            uint16_t *content_columns, uint16_t *content_rows,
                            unsigned new_size);

/* menu zoom must not depend on keybindings: a config file with any custom
   keybind= line replaces the default binding set, which would otherwise make
   menu zoom clicks dead. execute the size change directly. */
static unsigned g_initial_font_size = 0;

static void menu_apply_zoom(SDL_Window *window, Presenter *presenter, TermRenderer **renderer_slot,
                            UiConfig *ui_config, TerminalSession sessions[PTY_HUB_MAX_SESSIONS],
                            TerminalTab tabs[PTY_HUB_MAX_SESSIONS],
                            uint16_t *content_columns, uint16_t *content_rows,
                            UiAction action)
{
    unsigned new_size = ui_config->font_size;
    if (action == UI_ACTION_FONT_ZOOM_IN) new_size++;
    else if (action == UI_ACTION_FONT_ZOOM_OUT) new_size--;
    else new_size = g_initial_font_size != 0 ? g_initial_font_size : 14;
    (void)apply_font_size(window, presenter, renderer_slot, ui_config, sessions, tabs,
                          content_columns, content_rows, new_size);
}

static bool apply_font_size(SDL_Window *window, Presenter *presenter, TermRenderer **renderer_slot,
                            UiConfig *ui_config, TerminalSession sessions[PTY_HUB_MAX_SESSIONS],
                            TerminalTab tabs[PTY_HUB_MAX_SESSIONS],
                            uint16_t *content_columns, uint16_t *content_rows,
                            unsigned new_size)
{
    if (new_size < 6u || new_size > 48u || *renderer_slot == NULL) return false;
    unsigned old_size = ui_config->font_size;
    ui_config->font_size = new_size;
    TermRendererConfig renderer_config;
    renderer_config_from_ui(ui_config, &renderer_config);
    /* Only the new font metrics are needed to compute the final grid.
       Avoid allocating a temporary framebuffer at the old cell count. */
    TermRenderer *replacement = term_renderer_prepare_zoom(&presenter->zoom_cache, &renderer_config);
    if (replacement == NULL) {
        ui_config->font_size = old_size;
        return false;
    }
    /* bind the window surface pixels BEFORE the resize below: without this
       the fresh renderer allocates a private full-window framebuffer and
       then the resize allocates another (freeing the first), only for the
       next present to bind the external pixels and discard the second.
       repeated zoom cycles churned ~2MiB of full-surface buffers per step
       through the ASan quarantine. the resize's allocate_image keeps the
       external binding and only rebuilds the pixman image wrapper */
    bool previous_direct = presenter->direct_surface;
    if (presenter->use_window_surface) {
        (void)presenter_bind_window_surface(window, presenter, replacement);
    }
    int pixel_width = 0;
    int pixel_height = 0;
    if (!SDL_GetWindowSizeInPixels(window, &pixel_width, &pixel_height) || pixel_width <= 0 || pixel_height <= 0) {
        term_renderer_free(replacement);
        presenter->direct_surface = previous_direct;
        ui_config->font_size = old_size;
        return false;
    }
    int usable_w = pixel_width - (int)(2u * g_pad_x);
    int usable_h = pixel_height - (int)(2u * g_pad_y);
    if (usable_w < 1) usable_w = 1;
    if (usable_h < 1) usable_h = 1;
    uint16_t columns = (uint16_t)(usable_w / term_renderer_cell_width(replacement));
    int cell_h_px = term_renderer_cell_height(replacement);
    int strip_px = cell_h_px + cell_h_px / 2;
    int content_h = usable_h - strip_px;
    if (content_h < cell_h_px) content_h = cell_h_px;
    uint16_t rows = (uint16_t)(content_h / cell_h_px);
    rows = clamp_rows_to_window(rows, cell_h_px, pixel_height);
    if (columns < 4) columns = 4;
    if (columns > MAX_COLUMNS) columns = MAX_COLUMNS;
    /* the renderer surface reserves two extra rows (tab strip + slack) and
       its per-frame row arrays are MAX_ROWS entries: never exceed
       MAX_ROWS - 2 content rows or draw_view rejects the frame as too tall */
    if (rows > MAX_ROWS - 2u) rows = (uint16_t)(MAX_ROWS - 2u);
    if (!term_renderer_resize(replacement, columns, (uint16_t)(rows + 2u))) {
        term_renderer_free(replacement);
        presenter->direct_surface = previous_direct;
        ui_config->font_size = old_size;
        return false;
    }
    term_renderer_commit_zoom(&presenter->zoom_cache, replacement, *renderer_slot);
    presenter->zoom_expiry_ms = SDL_GetTicks() + 3000u;
    *renderer_slot = replacement;
    if (presenter->use_window_surface) {
        (void)presenter_bind_window_surface(window, presenter, replacement);
    } else {
        SDL_DestroyTexture(presenter->texture);
        presenter->texture = presenter_create_texture(presenter, replacement);
    }
    *content_columns = columns;
    *content_rows = rows;
    sync_all_tab_layouts(tabs, sessions, columns, rows);
    return true;
}

static bool platform_color_scheme_dark(const UiConfig *config)
{
    SDL_SystemTheme theme = SDL_GetSystemTheme();
    if (theme == SDL_SYSTEM_THEME_DARK) return true;
    if (theme == SDL_SYSTEM_THEME_LIGHT) return false;
    unsigned luminance = (unsigned)config->background[0] * 299u +
                         (unsigned)config->background[1] * 587u +
                         (unsigned)config->background[2] * 114u;
    return luminance < 128000u;
}

static bool font_memory_load(const char *path, const uint8_t **data, size_t *size,
                             void **cookie, void *userdata)
{
    FontBroker *broker = userdata;
    FontBrokerMemory *memory = calloc(1, sizeof(*memory));
    if (memory == NULL) return false;
    if (!font_broker_load(broker, path, memory)) {
        free(memory);
        return false;
    }
    *data = memory->mapping;
    *size = memory->length;
    *cookie = memory;
    return true;
}

static void font_memory_release(void *cookie, void *userdata)
{
    (void)userdata;
    FontBrokerMemory *memory = cookie;
    if (memory != NULL) {
        font_broker_memory_release(memory);
        free(memory);
    }
}

static void wake_sdl_event_loop(void *userdata)
{
    uint32_t event_type = *(uint32_t *)userdata;
    SDL_Event event;
    SDL_zero(event);
    event.type = event_type;
    (void)SDL_PushEvent(&event);
}

static void erase_all_data_now(SessionBroker *broker, FILE *history_file, int session_fd,
                               int scrollback_export_fd)
{
    /* The UI is seccomp-confined without unlink/open. Erase open files by
       truncating their pre-sandbox descriptors, and ask the privileged
       session broker to remove the fixed state files and crash logs. */
    if (history_file != NULL) {
        (void)fflush(history_file);
        int truncated = ftruncate(fileno(history_file), 0);
        (void)truncated;
        (void)lseek(fileno(history_file), 0, SEEK_SET);
        clearerr(history_file);
    }
    if (session_fd >= 0) {
        int truncated = ftruncate(session_fd, 0);
        (void)truncated;
        (void)lseek(session_fd, 0, SEEK_SET);
    }
    if (scrollback_export_fd >= 0) {
        int truncated = ftruncate(scrollback_export_fd, 0);
        (void)truncated;
    }
    if (broker != NULL) (void)session_broker_erase_data(broker);
}

int niatemu_platform_run(int argc, char **argv)
{
    for (int argi = 1; argi < argc; argi++) {
        if (strcmp(argv[argi], "--version") == 0) {
            (void)printf("niatemu %s\n", NIATEMU_VERSION);
            return 0;
        }
        if (strcmp(argv[argi], "--help") == 0) {
            (void)printf("usage: niatemu [shell-command]\n"
                         "  niatemu is a low-memory security-hardened terminal emulator.\n"
                         "  configuration: ~/.config/niatemu/config.ini (see README)\n"
                         "  --version   print version and exit\n"
                         "  --help      print this text and exit\n");
            return 0;
        }
    }
#if defined(__linux__)
    /* memory footprint: glibc otherwise spawns up to 8*ncores per-thread
     * arenas, each retaining freed heap instead of returning it (observed
     * as bounded ~1.2 MiB RSS steps that never come back). cap arenas so
     * retention stays bounded and periodic malloc_trim() below can
     * actually return memory to the kernel. */
    mallopt(M_ARENA_MAX, 2);
#endif
    /* Keep every helper, parser and tab shell in one application cgroup
       so monitors that aggregate by application include the whole process
       tree. Must run before the first broker/helper fork. */
    (void)app_scope_register();
    FontBroker font_broker;
    font_broker_init(&font_broker);
    bool font_broker_available = font_broker_start(&font_broker);
    if (font_broker_available) {
        fcft_set_memory_face_loader(font_memory_load, font_memory_release, &font_broker);
        g_lazy_fonts = true;
    }
    UrlBroker url_broker;
    url_broker_init(&url_broker);
    (void)url_broker_start(&url_broker);
    (void)argc;
    int adopt_fd = -1;
    int adopt_state_fd = -1;
    int adopt_shm_fd = -1;
#ifndef NIATEMU_ISOLATED
    (void)adopt_shm_fd;
#endif
    const char *adopt_state = NULL;
    const char *shell = getenv("SHELL");
    for (int argi = 1; argi < argc; argi++) {
        if (strncmp(argv[argi], "--adopt-fd=", 11) == 0) {
            adopt_fd = atoi(argv[argi] + 11);
        } else if (strncmp(argv[argi], "--adopt-state-fd=", 17) == 0) {
            adopt_state_fd = atoi(argv[argi] + 17);
        } else if (strncmp(argv[argi], "--adopt-shm-fd=", 15) == 0) {
            adopt_shm_fd = atoi(argv[argi] + 15);
        } else if (strncmp(argv[argi], "--adopt-state=", 14) == 0) {
            adopt_state = argv[argi] + 14;
        } else if (argv[argi][0] != '-') {
            shell = argv[argi];
        }
    }
    if (shell == NULL) {
        shell = "/bin/sh";
    }

    /* These survived the detached window's exec only for the handoff.
       Do not carry them through a second exec into the image helper. */
    if (adopt_fd >= 0) (void)fcntl(adopt_fd, F_SETFD, FD_CLOEXEC);
    if (adopt_state_fd >= 0) (void)fcntl(adopt_state_fd, F_SETFD, FD_CLOEXEC);
    if (adopt_shm_fd >= 0) (void)fcntl(adopt_shm_fd, F_SETFD, FD_CLOEXEC);

    SessionBroker session_broker;
    session_broker_init(&session_broker);
    bool session_broker_available = session_broker_start(&session_broker, shell);
#ifdef NIATEMU_ISOLATED
    /* the ui is about to be seccomp-confined — all parser spawning must go
       through the broker, which forked before the sandbox exists */
    if (session_broker_available) iso_shim_set_broker(&session_broker);
#endif


    UiConfig ui_config;
    ui_config_defaults(&ui_config);
    const char *explicit_config = getenv("NIATEMU_CONFIG");
    if (!ui_config_load_default(&ui_config) && explicit_config != NULL && *explicit_config != '\0') {
        fprintf(stderr, "invalid configuration file '%s'; using defaults\n", explicit_config);
    }
    cfg_initial_columns = (uint16_t)ui_config.window_columns;
    cfg_initial_rows = (uint16_t)ui_config.window_rows;
    if (cfg_initial_columns > MAX_COLUMNS) cfg_initial_columns = MAX_COLUMNS;
    if (cfg_initial_rows > MAX_ROWS - 2u) cfg_initial_rows = MAX_ROWS - 2u;
    g_pad_x = ui_config.window_padding_x;
    g_pad_y = ui_config.window_padding_y;
    g_dim_alpha = ui_config.inactive_dim_alpha;

    FILE *history_file = NULL;
    if (ui_config.history_file[0] != '\0') {
        /* command history holds everything the user ever ran — never follow
           symlinks (a planted link in a shared or restored directory must not
           redirect the append into an attacker-chosen file) and never leave
           permissions to the umask lottery */
        int history_fd = open(ui_config.history_file, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (history_fd >= 0) {
            (void)fchmod(history_fd, 0600);
            history_file = fdopen(history_fd, "ae");
            if (history_file == NULL) close(history_fd);
        }
        if (history_file == NULL) {
            fprintf(stderr, "failed to open history file '%s'; history disabled\n", ui_config.history_file);
        }
    }

    /* the scrollback export file survives the removal of the user-facing
       mirror feature as the pager's scratch medium only: the scrollback
       pager action dumps scrollback here and opens it read-only. it lives
       in the state directory and is never user-configured anymore */
    char scrollback_export_path[1024];
    {
        const char *state_home = getenv("XDG_STATE_HOME");
        const char *home = getenv("HOME");
        if (state_home != NULL && state_home[0] != '\0') {
            snprintf(scrollback_export_path, sizeof(scrollback_export_path), "%s/niatemu/scrollback-export", state_home);
        } else if (home != NULL && home[0] != '\0') {
            snprintf(scrollback_export_path, sizeof(scrollback_export_path), "%s/.local/state/niatemu/scrollback-export", home);
        } else {
            scrollback_export_path[0] = '\0';
        }
    }
    int scrollback_export_fd = -1;
    if (scrollback_export_path[0] != '\0') {
        /* the parent directory does not exist on a fresh xdg state home —
           without creating it the pager was silently broken for every
           first-run user (the same recursive mkdir the session file uses) */
        char export_directory[1024];
        snprintf(export_directory, sizeof(export_directory), "%s", scrollback_export_path);
        char *export_slash = strrchr(export_directory, '/');
        if (export_slash != NULL) {
            *export_slash = '\0';
            char *component = export_directory + 1;
            while (*component != '\0') {
                if (*component == '/') {
                    *component = '\0';
                    (void)mkdir(export_directory, 0700);
                    *component = '/';
                }
                component++;
            }
            (void)mkdir(export_directory, 0700);
        }
        scrollback_export_fd = open(scrollback_export_path, O_RDWR | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
        if (scrollback_export_fd >= 0) (void)fcntl(scrollback_export_fd, F_SETFD, FD_CLOEXEC);
        else fprintf(stderr, "failed to open scrollback export file '%s'; pager disabled\n", scrollback_export_path);
    }

    int session_fd = -1;
    WorkspaceSnapshot restore_snapshot;
    workspace_snapshot_init(&restore_snapshot);
    bool has_restore_snapshot = false;
    /* session persistence is on by default: users expect reopening the
       terminal to bring their workspace back, and an opt-in buried in the
       config file means the feature effectively does not exist. the file
       lives in the xdg state directory; session_file= in the config still
       overrides, and an explicit empty value disables persistence. */
    char default_session_path[1024];
    if (ui_config.session_file[0] == '\0') {
        const char *state_home = getenv("XDG_STATE_HOME");
        const char *home = getenv("HOME");
        if (state_home != NULL && state_home[0] != '\0') {
            snprintf(default_session_path, sizeof(default_session_path), "%s/niatemu/session", state_home);
        } else if (home != NULL && home[0] != '\0') {
            snprintf(default_session_path, sizeof(default_session_path), "%s/.local/state/niatemu/session", home);
        } else {
            default_session_path[0] = '\0';
        }
        if (default_session_path[0] != '\0') {
            char directory[1024];
            snprintf(directory, sizeof(directory), "%s", default_session_path);
            char *slash = strrchr(directory, '/');
            if (slash != NULL) {
                *slash = '\0';
                char *component = directory + 1;
                while (*component != '\0') {
                    if (*component == '/') {
                        *component = '\0';
                        (void)mkdir(directory, 0700);
                        *component = '/';
                    }
                    component++;
                }
                (void)mkdir(directory, 0700);
            }
            snprintf(ui_config.session_file, sizeof(ui_config.session_file), "%s", default_session_path);
        }
    }
    if (ui_config.session_file[0] != '\0') {
        session_fd = open(ui_config.session_file, O_RDWR | O_CREAT, 0600);
        if (session_fd >= 0) (void)fcntl(session_fd, F_SETFD, FD_CLOEXEC);
        if (session_fd < 0) {
            fprintf(stderr, "failed to open session file '%s'; session persistence disabled\n", ui_config.session_file);
        } else if (adopt_fd < 0 && adopt_state_fd < 0 && adopt_state == NULL) {
            /* A detached tab already has live state. Replaying the previous
               window's autosave here doubles its tabs and replaces its title. */
            size_t serialized_capacity = 65536u + WORKSPACE_MAX_TABS * WORKSPACE_SCROLLBACK_CAPACITY * 2u;
            char *serialized = malloc(serialized_capacity);
            if (serialized != NULL) {
                ssize_t length = read(session_fd, serialized, serialized_capacity - 1u);
                if (length > 0) {
                    has_restore_snapshot = workspace_snapshot_parse(&restore_snapshot, serialized, (size_t)length);
                }
                free(serialized);
            }
        }
    }
    char initial_process_directory[1024] = {0};
    if (getcwd(initial_process_directory, sizeof(initial_process_directory)) == NULL) {
        initial_process_directory[0] = '\0';
    }

    TermConfig config = {
        .columns = cfg_initial_columns,
        .rows = cfg_initial_rows,
        .max_columns = MAX_COLUMNS,
        .max_rows = MAX_ROWS,
        .scrollback_lines = (uint16_t)ui_config.scrollback_lines,
    };
    const char *initial_working_directory = initial_process_directory;
    if (has_restore_snapshot) {
        for (unsigned pane_index = 0; pane_index < WORKSPACE_MAX_PANES; pane_index++) {
            if (restore_snapshot.panes[pane_index].present &&
                restore_snapshot.panes[pane_index].tab_slot == 0 &&
                restore_snapshot.panes[pane_index].working_directory[0] != '\0') {
                initial_working_directory = restore_snapshot.panes[pane_index].working_directory;
                break;
            }
        }
    }
    if (ui_config.shell_integration && shell_is_bash(shell) &&
        shell_integration_write_rc(g_integration_rc, sizeof(g_integration_rc))) {
        (void)snprintf(g_integration_command, sizeof(g_integration_command), "exec %s --rcfile %s", shell, g_integration_rc);
    }
#ifdef NIATEMU_ISOLATED
    /* the first terminal's parser must run the same command the legacy
       pty spawn would have: the integration wrapper when active, the
       positional shell/command otherwise */
    iso_shim_set_next_command(g_integration_command[0] != '\0' ? g_integration_command : shell,
                              initial_working_directory);
#endif
    TermError error = TERM_ERROR_NONE;
#ifdef NIATEMU_ISOLATED
    /* iso handoff adopt: the state memfd carries the handoff header (pid and
       dimensions); the shm memfd and control socket arrived as inherited fds.
       preset the shim so term_new below adopts the migrating parser instead
       of spawning a fresh one — the terminal appears exactly as it was,
       scrollback and screen state intact, and nothing is replayed */
    bool iso_adopting = false;
    if (adopt_shm_fd >= 0 && adopt_fd >= 0 && adopt_state_fd >= 0) {
        IsoHandoffHeader handoff;
        (void)lseek(adopt_state_fd, 0, SEEK_SET);
        ssize_t header_read = read(adopt_state_fd, &handoff, sizeof(handoff));
        if (header_read == (ssize_t)sizeof(handoff) && memcmp(handoff.magic, ISO_HANDOFF_MAGIC, 8) == 0) {
            iso_shim_set_adopt(adopt_fd, adopt_shm_fd, (pid_t)handoff.child_pid,
                               handoff.columns, handoff.rows);
            iso_adopting = true;
        } else {
            (void)lseek(adopt_state_fd, 0, SEEK_SET);
        }
    }
#endif
    TermTerminal *terminal = term_new(&config, &error);
    if (terminal == NULL) {
        fprintf(stderr, "failed to create terminal core: %d\n", (int)error);
        return 1;
    }
    term_set_initial_colors(terminal, ui_config.foreground, ui_config.background, (const uint8_t (*)[3])ui_config.palette);
    term_set_color_scheme_dark(terminal, platform_color_scheme_dark(&ui_config));

    TermRendererConfig renderer_config;
    renderer_config_from_ui(&ui_config, &renderer_config);
    TermRenderer *renderer = term_renderer_new_configured(cfg_initial_columns, (uint16_t)(cfg_initial_rows + 2u), &renderer_config);
    if (renderer == NULL) {
        fprintf(stderr, "failed to create renderer\n");
        term_free(terminal);
        return 1;
    }

    PosixPty pty = {.master = -1, .child = -1};
    bool initial_spawned;
#ifdef NIATEMU_ISOLATED
    /* tabs spawn with no explicit command — the fallback must resolve
       exactly like the legacy broker path: the integration wrapper when
       active, otherwise the same shell the first terminal uses (the
       positional command or $SHELL). resolving to getenv("SHELL") here
       would diverge whenever the positional command differs */
    iso_shim_set_shell_command(g_integration_command[0] != '\0' ? g_integration_command : shell);
    /* term_new already launched or adopted the shell via the parser.
       Never fork a second copy of the user's command in the UI. */
    if (!iso_adopting) {
        if (adopt_fd >= 0) close(adopt_fd);
        if (adopt_shm_fd >= 0) close(adopt_shm_fd);
    }
    pty.master = iso_shim_input_fd(terminal);
    pty.child = iso_shim_child_pid(terminal);
    initial_spawned = pty.master >= 0 && pty.child > 0;
    if (!initial_spawned) {
        fprintf(stderr, "failed to spawn isolated parser process\n");
    }
#else
    if (adopt_fd >= 0) {
        /* adopt mode: this window hosts a tab migrated from another window;
           the PTY master fd was inherited from the spawning process and the
           shell keeps running undisturbed */
        pty.master = adopt_fd;
        pty.child = -1;
        initial_spawned = true;
        if (fcntl(adopt_fd, F_GETFD) < 0) {
            fprintf(stderr, "adopt: fd %d invalid: %s\n", adopt_fd, strerror(errno));
        }
    } else if (g_integration_command[0] != '\0') {
        initial_spawned = posix_pty_spawn_command(&pty, g_integration_command, cfg_initial_columns, cfg_initial_rows, initial_working_directory);
        if (!initial_spawned) {
            fprintf(stderr, "failed to spawn integrated shell on PTY\n");
        }
    } else {
        initial_spawned = posix_pty_spawn_cwd(&pty, shell, cfg_initial_columns, cfg_initial_rows, initial_working_directory);
        if (!initial_spawned) {
            fprintf(stderr, "failed to spawn shell on PTY\n");
        }
    }
#endif
    if (!initial_spawned) {
        term_renderer_free(renderer);
        term_free(terminal);
        return 1;
    }

    (void)SDL_SetHint(SDL_HINT_FRAMEBUFFER_ACCELERATION, "0");
    /* opt in to application-rendered IME UI: without this hint SDL's ibus
       integration never forwards preedit (composition) or candidate events
       to the application — it only advertises IBUS_CAP_FOCUS — so on the
       dominant Linux IME stack (ibus) inline preedit would silently never
       appear. niatemu renders both composition text and the candidate list
       itself, so it requests both capabilities. */
    (void)SDL_SetHint(SDL_HINT_IME_IMPLEMENTED_UI, "composition,candidates");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        session_pty_close(&pty);
        term_renderer_free(renderer);
        term_free(terminal);
        return 1;
    }

    SDL_SetAppMetadata("niatemu", NIATEMU_VERSION, "ai.devin.niatemu");
    SDL_SetHint(SDL_HINT_APP_ID, "niatemu");
    SDL_Window *window = SDL_CreateWindow(
        "niatemu",
        term_renderer_pixel_width(renderer),
        term_renderer_pixel_height(renderer),
        SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_BORDERLESS);
    if (window == NULL) {
        fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        session_pty_close(&pty);
        term_renderer_free(renderer);
        term_free(terminal);
        return 1;
    }
    if (ui_config.quake_mode) {
        SDL_DisplayID display = SDL_GetDisplayForWindow(window);
        if (display != 0) {
            SDL_Rect bounds;
            if (SDL_GetDisplayBounds(display, &bounds)) {
                SDL_SetWindowPosition(window, bounds.x, bounds.y);
                SDL_SetWindowSize(window, bounds.w, term_renderer_pixel_height(renderer));
                SDL_SetWindowPosition(window, bounds.x, bounds.y);
            }
        }
    }

    SDL_SetWindowHitTest(window, niatemu_hit_test, NULL);

    /* restore the saved window size before first presentation so the
       workspace reopens at the geometry the user left it in (position is
       compositor-owned on wayland and deliberately not restored) */
    if (has_restore_snapshot && restore_snapshot.window_width != 0 && restore_snapshot.window_height != 0) {
        SDL_SetWindowSize(window, (int)restore_snapshot.window_width, (int)restore_snapshot.window_height);
    }

    Presenter presenter = {.window = window};
    /* window-surface presentation is the default: it avoids the texture copy
       and, with direct binding, the private framebuffer entirely — on a large
       window that is multiple megabytes of memory per instance. the env var
       remains as an escape hatch to the texture path */
    presenter.use_window_surface = getenv("NIATEMU_TEXTURE_PRESENT") == NULL && SDL_GetWindowSurface(window) != NULL;
    if (!presenter.use_window_surface) {
        /* renderer selection: the software renderer presents through the
           window-system framebuffer path (XShm on X11) at a fraction of the
           memory cost of a GL renderer — niatemu renders into a pixman CPU
           framebuffer anyway, so GPU acceleration adds nothing. on wayland
           there is no framebuffer path in SDL3 (the wayland backend only
           supports EGL presentation), so the default GL renderer is the
           only option there. */
        const char *video_driver = SDL_GetCurrentVideoDriver();
        (void)video_driver;
        /* try the software renderer first on every driver: with the wl_shm
           window framebuffer support in our SDL build it presents without any
           GL driver stack even on wayland. fall back to the SDL default
           (GL) when the software path is unavailable, e.g. a compositor or
           SDL build without the shm framebuffer. */
        presenter.renderer = SDL_CreateRenderer(window, "software");
        if (presenter.renderer == NULL) {
            presenter.renderer = SDL_CreateRenderer(window, NULL);
        }
        presenter.texture = presenter_create_texture(&presenter, renderer);
    }
    if (!presenter.use_window_surface && (presenter.renderer == NULL || presenter.texture == NULL)) {
        fprintf(stderr, "SDL presentation setup failed: %s\n", SDL_GetError());
        presenter_destroy(&presenter);
        SDL_DestroyWindow(window);
        SDL_Quit();
        session_pty_close(&pty);
        term_renderer_free(renderer);
        term_free(terminal);
        return 1;
    }
    if (ui_config.opacity < 1.0f && !SDL_SetWindowOpacity(window, ui_config.opacity)) {
        fprintf(stderr, "failed to set window opacity: %s\n", SDL_GetError());
    }
    (void)SDL_StartTextInput(window);

    uint32_t registered_event_base = SDL_RegisterEvents(2);
    uint32_t pty_event_type = registered_event_base;
    blink_event_type = registered_event_base == (uint32_t)-1 ? 0 : registered_event_base + 1u;
    /* One hub per UI process. Leave its 16 x 256 KiB rings in demand-zero
       storage: a stack hub faults every page at startup under stack-clash
       protection and auto-init, even when only one tab is used. */
    static PtyHub pty_hub;
    if (pty_event_type == (uint32_t)-1 || !pty_hub_start(&pty_hub, wake_sdl_event_loop, &pty_event_type)) {
        fprintf(stderr, "failed to initialize PTY hub\n");
        presenter_destroy(&presenter);
        SDL_DestroyWindow(window);
        SDL_Quit();
        session_pty_close(&pty);
        term_renderer_free(renderer);
        term_free(terminal);
        return 1;
    }
    g_output_hub = &pty_hub;
    int initial_hub_slot = pty_hub_attach(&pty_hub, pty.master);
    if (initial_hub_slot < 0) {
        fprintf(stderr, "failed to attach initial PTY\n");
        g_output_hub = NULL;
    pty_hub_stop(&pty_hub);
        presenter_destroy(&presenter);
        SDL_DestroyWindow(window);
        SDL_Quit();
        session_pty_close(&pty);
        term_renderer_free(renderer);
        term_free(terminal);
        return 1;
    }
    SDL_TimerID blink_timer = blink_event_type != 0 ? SDL_AddTimer(500, blink_timer_callback, NULL) : 0;

    ControlServer control_server = {0};
    bool control_server_enabled = false;
    X11Dock *x11_dock = NULL;
    int dock_published_strip_h = 0;
    bool tab_drag_out = false;
    char dock_target_socket[X11_DOCK_SOCKET_CAPACITY] = "";
    uint32_t dock_target_xid = 0;
    uint32_t dock_marked_xid = 0;
    uint32_t dock_last_mark_ms = 0;
    uint64_t dock_mark_refresh_ticks = 0;
    {
        /* the control server always runs: tab migration needs its adopt
           endpoint in every window. the dangerous text command channel
           (keystroke injection etc.) stays gated behind remote_control */
        if (!control_server_start(&control_server, getenv("NIATEMU_CONTROL_SOCKET"), ui_config.remote_control)) {
            fprintf(stderr, "remote control was enabled but its secure socket could not be initialized\n");
            if (blink_timer != 0) (void)SDL_RemoveTimer(blink_timer);
            g_output_hub = NULL;
    pty_hub_stop(&pty_hub);
            presenter_destroy(&presenter);
            SDL_DestroyWindow(window);
            SDL_Quit();
            session_pty_close(&pty);
            term_renderer_free(renderer);
            term_free(terminal);
            return 1;
        }
        control_server_set_wake_callback(&control_server, control_wake_push_event, NULL);
        control_server_enabled = true;
    }
    {
        /* x11 only: publish this window's strip geometry for cross-window
           tab docking. wayland never reveals other windows' positions, so
           docking is impossible there by design and stays disabled. */
        const char *dock_driver = SDL_GetCurrentVideoDriver();
        if (getenv("NIATEMU_DISABLE_X11_DOCK") == NULL &&
            dock_driver != NULL && strcmp(dock_driver, "x11") == 0) {
            SDL_PropertiesID window_props = SDL_GetWindowProperties(window);
            uint32_t xid = (uint32_t)SDL_GetNumberProperty(window_props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
            if (xid != 0) x11_dock = x11_dock_open(xid);
        }
    }

    /* the image decoder child must exist before the sandbox lands: it is
       forked here, outside the sandbox, and immediately installs its own
       stricter filter. decode requests then cross process memory boundaries
       for the rest of the session */
    static ImageDecoderChild image_decoder;
    bool image_decoder_ready = image_decoder_start(&image_decoder);
    if (image_decoder_ready) g_image_decoder = &image_decoder;
    (void)signal(SIGPIPE, SIG_IGN);

    SandboxResult sandbox_result = platform_sandbox_enter();
    if (sandbox_result == SANDBOX_FAILED) {
        fprintf(stderr, "required platform sandbox could not be enabled\n");
        if (blink_timer != 0) (void)SDL_RemoveTimer(blink_timer);
        if (control_server_enabled) control_server_stop(&control_server);
        g_output_hub = NULL;
    pty_hub_stop(&pty_hub);
        presenter_destroy(&presenter);
        SDL_DestroyWindow(window);
        SDL_Quit();
        session_pty_close(&pty);
        term_renderer_free(renderer);
        term_free(terminal);
        image_decoder_stop(&image_decoder);
        g_image_decoder = NULL;
        return 1;
    }
    TerminalSession sessions[PTY_HUB_MAX_SESSIONS] = {0};
    TerminalTab tabs[PTY_HUB_MAX_SESSIONS] = {0};
    tabs[0].active = true;
    split_layout_init(&tabs[0].layout, 0);
    sessions[0].active = true;
    sessions[0].tab_index = 0;
    sessions[0].terminal = terminal;
    sessions[0].pty = pty;
    sessions[0].hub_slot = initial_hub_slot;
    /* zero, not current — see terminal_session_create: anything pushed
       before tracking starts must still reach the persistent history */
    sessions[0].ui.previous_scrollback_count = 0;
    sessions[0].ui.previous_scrollback_epoch = 0;
    snprintf(sessions[0].fallback_working_directory, sizeof(sessions[0].fallback_working_directory),
             "%s", initial_working_directory);
#ifdef NIATEMU_ISOLATED
    if (iso_adopting) {
        /* the parser kept its own state — replaying the scrollback would
           duplicate content it already holds. only the tab title and cwd
           metadata are worth lifting out of the post-header snapshot */
        size_t remaining = 0;
        IsoHandoffHeader already_read;
        (void)lseek(adopt_state_fd, 0, SEEK_SET);
        ssize_t again = read(adopt_state_fd, &already_read, sizeof(already_read));
        if (again == (ssize_t)sizeof(already_read)) {
            char *snapshot_text = malloc(1u << 20);
            if (snapshot_text != NULL) {
                ssize_t text_length = read(adopt_state_fd, snapshot_text, (1u << 20) - 1u);
                if (text_length > 0) {
                    remaining = (size_t)text_length;
                    WorkspaceSnapshot adopt_snapshot;
                    workspace_snapshot_init(&adopt_snapshot);
                    if (workspace_snapshot_parse(&adopt_snapshot, snapshot_text, remaining)) {
                        for (unsigned scan = 0; scan < WORKSPACE_MAX_PANES; scan++) {
                            if (!adopt_snapshot.panes[scan].present) continue;
                            if (adopt_snapshot.panes[scan].working_directory[0] != '\0') {
                                snprintf(sessions[0].fallback_working_directory,
                                         sizeof(sessions[0].fallback_working_directory), "%s",
                                         adopt_snapshot.panes[scan].working_directory);
                            }
                            break;
                        }
                        for (unsigned scan = 0; scan < WORKSPACE_MAX_TABS; scan++) {
                            if (adopt_snapshot.tabs[scan].present && adopt_snapshot.tabs[scan].title[0] != '\0') {
                                session_restore_title(&sessions[0], adopt_snapshot.tabs[scan].title);
                                break;
                            }
                        }
                    }
                }
                free(snapshot_text);
            }
        }
        close(adopt_state_fd);
        adopt_state_fd = -1;
    }
#endif
    if (adopt_state_fd >= 0) {
        /* state arrives in an inherited anonymous fd (memfd) so the sandboxed
           process never needs open() to receive it */
        char *serialized = malloc(1u << 20);
        if (serialized != NULL) {
            ssize_t adopt_length = read(adopt_state_fd, serialized, (1u << 20) - 1u);
            if (adopt_length > 0) {
                WorkspaceSnapshot adopt_snapshot;
                workspace_snapshot_init(&adopt_snapshot);
                if (workspace_snapshot_parse(&adopt_snapshot, serialized, (size_t)adopt_length)) {
                    for (unsigned scan = 0; scan < WORKSPACE_MAX_PANES; scan++) {
                        if (!adopt_snapshot.panes[scan].present) continue;
                        workspace_replay_scrollback(terminal, &adopt_snapshot.panes[scan]);
                        if (adopt_snapshot.panes[scan].working_directory[0] != '\0') {
                            snprintf(sessions[0].fallback_working_directory,
                                     sizeof(sessions[0].fallback_working_directory), "%s",
                                     adopt_snapshot.panes[scan].working_directory);
                        }
                        break;
                    }
                    for (unsigned scan = 0; scan < WORKSPACE_MAX_TABS; scan++) {
                        if (adopt_snapshot.tabs[scan].present && adopt_snapshot.tabs[scan].title[0] != '\0') {
                            session_restore_title(&sessions[0], adopt_snapshot.tabs[scan].title);
                            break;
                        }
                    }
                }
            }
            free(serialized);
        }
        close(adopt_state_fd);
    } else if (adopt_state != NULL) {
        int adopt_file = open(adopt_state, O_RDONLY);
        if (adopt_file >= 0) {
            char *serialized = malloc(1u << 20);
            if (serialized != NULL) {
                ssize_t adopt_length = read(adopt_file, serialized, (1u << 20) - 1u);
                if (adopt_length > 0) {
                    WorkspaceSnapshot adopt_snapshot;
                    workspace_snapshot_init(&adopt_snapshot);
                    if (workspace_snapshot_parse(&adopt_snapshot, serialized, (size_t)adopt_length)) {
                        for (unsigned scan = 0; scan < WORKSPACE_MAX_PANES; scan++) {
                            if (!adopt_snapshot.panes[scan].present) continue;
                            workspace_replay_scrollback(terminal, &adopt_snapshot.panes[scan]);
                            if (adopt_snapshot.panes[scan].working_directory[0] != '\0') {
                                snprintf(sessions[0].fallback_working_directory,
                                         sizeof(sessions[0].fallback_working_directory), "%s",
                                         adopt_snapshot.panes[scan].working_directory);
                            }
                            break;
                        }
                        for (unsigned scan = 0; scan < WORKSPACE_MAX_TABS; scan++) {
                            if (adopt_snapshot.tabs[scan].present && adopt_snapshot.tabs[scan].title[0] != '\0') {
                                session_restore_title(&sessions[0], adopt_snapshot.tabs[scan].title);
                                break;
                            }
                        }
                    }
                }
                free(serialized);
            }
            close(adopt_file);
        }
        (void)unlink(adopt_state); /* DEBUGKEEP */
    }
    if (has_restore_snapshot) {
        for (unsigned tab_slot = 0; tab_slot < WORKSPACE_MAX_TABS; tab_slot++) {
            if (!restore_snapshot.tabs[tab_slot].present) continue;
            int pane_session[WORKSPACE_MAX_PANES];
            for (unsigned init = 0; init < WORKSPACE_MAX_PANES; init++) pane_session[init] = -1;
            bool first_pane_done = false;
            for (unsigned pane_index = 0; pane_index < WORKSPACE_MAX_PANES; pane_index++) {
                const WorkspacePaneSnapshot *pane = NULL;
                for (unsigned scan = 0; scan < WORKSPACE_MAX_PANES; scan++) {
                    if (restore_snapshot.panes[scan].present &&
                        restore_snapshot.panes[scan].tab_slot == tab_slot &&
                        restore_snapshot.panes[scan].pane_index == pane_index) {
                        pane = &restore_snapshot.panes[scan];
                        break;
                    }
                }
                if (pane == NULL) continue;
                const char *directory = pane->working_directory[0] != '\0'
                    ? pane->working_directory : initial_process_directory;
                unsigned session_slot = PTY_HUB_MAX_SESSIONS;
                if (tab_slot == 0 && !first_pane_done) {
                    session_slot = 0;
                } else {
                    for (unsigned scan = 0; scan < PTY_HUB_MAX_SESSIONS; scan++) {
                        if (!sessions[scan].active) {
                            session_slot = scan;
                            break;
                        }
                    }
                    if (session_slot == PTY_HUB_MAX_SESSIONS) break;
                    TermConfig pane_config = config;
                    if (!terminal_session_create(&sessions[session_slot], &pane_config, &ui_config,
                                                 &session_broker, &pty_hub,
                                                 cfg_initial_columns, cfg_initial_rows, directory, NULL)) {
                        break;
                    }
                }
                sessions[session_slot].tab_index = (int)tab_slot;
                pane_session[pane_index] = (int)session_slot;
                if (!first_pane_done) {
                    session_restore_title(&sessions[session_slot], restore_snapshot.tabs[tab_slot].title);
                    first_pane_done = true;
                }
                workspace_replay_scrollback(sessions[session_slot].terminal, pane);
            }
            if (!first_pane_done) continue;
            tabs[tab_slot].active = true;
            tabs[tab_slot].layout.root = restore_snapshot.tabs[tab_slot].root;
            tabs[tab_slot].layout.active_node = restore_snapshot.tabs[tab_slot].active_node;
            tabs[tab_slot].layout.pane_count = restore_snapshot.tabs[tab_slot].pane_count;
            for (unsigned node_index = 0; node_index < SPLIT_LAYOUT_MAX_NODES; node_index++) {
                const WorkspaceNodeSnapshot *saved = &restore_snapshot.tabs[tab_slot].nodes[node_index];
                if (!saved->active) {
                    tabs[tab_slot].layout.nodes[node_index] = (SplitLayoutNode){
                        .active = false, .vertical = false, .parent = -1,
                        .first = -1, .second = -1, .pane = -1, .ratio = 50,
                    };
                    continue;
                }
                int pane = -1;
                if (saved->pane_index >= 0 && (unsigned)saved->pane_index < WORKSPACE_MAX_PANES &&
                    pane_session[saved->pane_index] >= 0) {
                    pane = pane_session[saved->pane_index];
                }
                tabs[tab_slot].layout.nodes[node_index] = (SplitLayoutNode){
                    .active = true,
                    .vertical = saved->vertical,
                    .parent = saved->parent,
                    .first = saved->first,
                    .second = saved->second,
                    .pane = pane,
                    .ratio = saved->ratio != 0 ? saved->ratio : 50,
                };
            }
            if (!split_layout_leaf_valid(&tabs[tab_slot].layout, tabs[tab_slot].layout.active_node) ||
                tabs[tab_slot].layout.nodes[tabs[tab_slot].layout.active_node].pane < 0 ||
                !sessions[tabs[tab_slot].layout.nodes[tabs[tab_slot].layout.active_node].pane].active) {
                for (unsigned node_index = 0; node_index < SPLIT_LAYOUT_MAX_NODES; node_index++) {
                    int pane = tabs[tab_slot].layout.nodes[node_index].pane;
                    if (tabs[tab_slot].layout.nodes[node_index].active && pane >= 0 && sessions[pane].active) {
                        tabs[tab_slot].layout.active_node = (int)node_index;
                        break;
                    }
                }
            }
        }
        reindex_tab_sessions(tabs, sessions);
    }
    unsigned restored_tab_count = 0;
    if (has_restore_snapshot) {
        for (unsigned tab_slot = 0; tab_slot < WORKSPACE_MAX_TABS; tab_slot++) {
            if (tabs[tab_slot].active) restored_tab_count++;
        }
    }
    unsigned active_index = 0;
    if (has_restore_snapshot && restore_snapshot.active_slot < PTY_HUB_MAX_SESSIONS &&
        tabs[restore_snapshot.active_slot].active) {
        int pane = tab_active_pane(tabs, sessions, restore_snapshot.active_slot);
        if (pane >= 0) active_index = (unsigned)pane;
    }
    int pending_switch = -1;
    /* tab migration executes deferred at the end of the loop body: the
       release frees the session's terminal, so running it inline inside
       event processing would leave the rest of the iteration touching
       freed memory through the `terminal` binding */
    int deferred_migration_pane = -1;
    char deferred_migration_socket[X11_DOCK_SOCKET_CAPACITY] = "";
    bool pending_close = false;
    bool window_fullscreen_target = false;
    bool pending_new_tab = false;
    bool close_after_switch = false;
    uint16_t content_columns = cfg_initial_columns;
    uint16_t content_rows = cfg_initial_rows;
    sync_all_tab_layouts(tabs, sessions, content_columns, content_rows);

    /* high-density displays: the renderer was built at scale 1 before the
       window existed (there is no display to measure yet). now that the
       window is realized, rebuild the font stack at the true pixel ratio so
       glyphs are rasterized — not upscaled — at device resolution. */
    float initial_scale = measure_window_scale(window);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wfloat-equal"
    if (initial_scale != 1.0f) {
#pragma GCC diagnostic pop
        g_font_scale = initial_scale;
        (void)apply_font_size(window, &presenter, &renderer, &ui_config, sessions, tabs,
                              &content_columns, &content_rows, ui_config.font_size);
    }

    if (g_initial_font_size == 0) g_initial_font_size = ui_config.font_size;
    bool running = true;
    uint64_t last_heap_trim_ms = SDL_GetTicks();
    uint64_t last_present_ns = 0;
    uint64_t frame_interval_ns = FRAME_INTERVAL_NS;
    SDL_Rect last_input_area = {0};
    int last_input_x = -1;
    bool dirty = true;
    uint32_t mouse_buttons = 0;
    bool blink_visible = true;
    uint64_t last_text_input_ms = 0;
    SessionUiState ui = sessions[0].ui;
    ContextMenu context_menu = {0};
    SettingsOverlay settings_overlay = {0};
    settings_overlay.expanded = -1;
    settings_overlay.expanded_hover = 0;
    TabRenameState tab_rename = {0};
    HamburgerMenu hamburger_menu = {0};
    bool window_focused = true;
    int divider_drag_node = -1;
    int tab_drag_pane = -1;
    int tab_drag_start_cell = -1;
    /* horizontal offset of the grab point inside the dragged tab, in
       logical strip pixels: the reorder math must evaluate where the TAB
       is, not where the pointer is — without it, grabbing a tab anywhere
       right of its center reorders the tab on the first motion event even
       though the pointer never moved, which is what scrambled the strip
       on plain tear-off drags */
    float tab_drag_grab_dx = 0.0f;
    /* close buttons fire on release, not press — and only when the release
       lands on the same button, so a press can still be cancelled by
       dragging away, exactly like browser tabs */
    int close_armed_pane = -1;
    unsigned close_armed_button = 0;
    bool scrollbar_dragging = false;
#define scroll_offset ui.scroll_offset
#define previous_scrollback_count ui.previous_scrollback_count
#define previous_scrollback_epoch ui.previous_scrollback_epoch
#define selection ui.selection
#define ime ui.ime
#define search ui.search
#define vi ui.vi
#define ime_key_suppresses_text ui.ime_key_suppresses_text
#define bell_flash_frames ui.bell_flash_frames
#define notification_frames ui.notification_frames
#define notification ui.notification
    if (restored_tab_count > 1u) {
        (void)snprintf(notification, sizeof(notification), "workspace restored: %u tabs", restored_tab_count);
        notification_frames = 240;
    }
#define hyperlink_prompt ui.hyperlink_prompt
#define close_confirm ui.close_confirm
#define erase_confirm ui.erase_confirm
#define paste_prompt ui.paste_prompt
#define osc52_prompt ui.osc52_prompt
#define url_hints ui.url_hints
#define unicode_input ui.unicode_input
    while (running) {
        terminal = sessions[active_index].terminal;
        pty = sessions[active_index].pty;
        ui = sessions[active_index].ui;
        if (control_server_enabled) {
            uint8_t command_buffer[CONTROL_COMMAND_CAPACITY];
            for (unsigned command_count = 0; command_count < 8; command_count++) {
                if (pending_close || pending_switch >= 0) break;
                ssize_t command_length = read(control_server_command_fd(&control_server), command_buffer, sizeof(command_buffer));
                if (command_length <= 0) break;
                uint8_t *newline = memchr(command_buffer, '\n', (size_t)command_length);
                size_t length = newline != NULL ? (size_t)(newline - command_buffer) : (size_t)command_length;
                if (length == 0) continue;
                if (command_buffer[0] == 'A') {
                    /* adopt a migrated tab: fds were received by the control
                       server thread and remain valid in this process */
                    int adopt_master = 0;
                    int adopt_statefd = 0;
                    int adopt_shmfd = 0;
                    bool master_seen = false;
                    bool state_seen = false;
                    bool shm_seen = false;
#ifndef NIATEMU_ISOLATED
                    (void)shm_seen;
                    (void)adopt_shmfd;
#endif
                    int *fd_target = &adopt_master;
                    for (unsigned fd_scan = 1; fd_scan < length; fd_scan++) {
                        uint8_t fd_digit = command_buffer[fd_scan];
                        if (fd_digit >= '0' && fd_digit <= '9') {
                            *fd_target = *fd_target * 10 + (fd_digit - '0');
                            if (fd_target == &adopt_master) master_seen = true;
                            else if (fd_target == &adopt_statefd) state_seen = true;
                            else shm_seen = true;
                        } else if (fd_digit == ':') {
                            if (fd_target == &adopt_master) fd_target = &adopt_statefd;
                            else fd_target = &adopt_shmfd;
                        }
                    }
                    if (!master_seen || !state_seen) {
                        adopt_master = -1;
                        adopt_statefd = -1;
                    }
                    if (adopt_master >= 0 && adopt_statefd >= 0) {
#ifdef NIATEMU_ISOLATED
                        bool valid_handoff = false;
                        if (shm_seen && adopt_shmfd >= 0) {
                            /* isolated handoff: the parser process migrates
                               wholesale — read the handoff header for pid and
                               dimensions, preset the shim and let the regular
                               adopt path's term_new pick it up */
                            IsoHandoffHeader handoff;
                            (void)lseek(adopt_statefd, 0, SEEK_SET);
                            ssize_t got_header = read(adopt_statefd, &handoff, sizeof(handoff));
                            if (got_header == (ssize_t)sizeof(handoff) &&
                                memcmp(handoff.magic, ISO_HANDOFF_MAGIC, 8) == 0) {
                                iso_shim_set_adopt(adopt_master, adopt_shmfd, (pid_t)handoff.child_pid,
                                                   handoff.columns, handoff.rows);
                                valid_handoff = true;
                            }
                        }
                        if (!valid_handoff) {
                            close(adopt_master);
                            close(adopt_statefd);
                            if (shm_seen && adopt_shmfd >= 0) close(adopt_shmfd);
                            continue;
                        }
#endif
                        TermConfig adopt_config = config;
                        adopt_config.columns = content_columns;
                        adopt_config.rows = content_rows;
                        unsigned adopt_slot = 0;
                        if (getenv("NIATEMU_DEBUG_DRAG") != NULL) {
                            fprintf(stderr, "adopt command received master=%d state=%d\n",
                                    adopt_master, adopt_statefd);
                        }
                        if (adopt_migrated_tab(sessions, tabs, &adopt_config, &ui_config,
                                               &pty_hub, adopt_master, adopt_statefd, &adopt_slot)) {
                            pending_switch = (int)adopt_slot;
                            dirty = true;
                            if (getenv("NIATEMU_DEBUG_DRAG") != NULL)
                                fprintf(stderr, "adopt succeeded slot=%u\n", adopt_slot);
                        } else {
                            if (getenv("NIATEMU_DEBUG_DRAG") != NULL)
                                fprintf(stderr, "adopt_migrated_tab FAILED\n");
#ifdef NIATEMU_ISOLATED
                            /* term_new consumes both descriptors. If no
                               slot was available it was never called. */
                            iso_shim_discard_adopt();
#else
                            close(adopt_master);
#endif
                        }
                        close(adopt_statefd);
                    }
                } else if (command_buffer[0] == 'T') {
                    size_t index = 1;
                    unsigned target = active_index;
                    if (index < length && command_buffer[index] == '@') {
                        index++;
                        target = 0;
                        while (index < length && command_buffer[index] >= '0' && command_buffer[index] <= '9') {
                            target = target * 10u + (unsigned)(command_buffer[index] - '0');
                            index++;
                        }
                        if (index < length && command_buffer[index] == ':') index++;
                    }
                    uint8_t bytes[256];
                    size_t byte_count = 0;
                    for (; index + 1u < length && byte_count < sizeof(bytes); index += 2u) {
                        int high = control_hex_value(command_buffer[index]);
                        int low = control_hex_value(command_buffer[index + 1u]);
                        if (high < 0 || low < 0) break;
                        bytes[byte_count++] = (uint8_t)((high << 4) | low);
                    }
                    if (target < PTY_HUB_MAX_SESSIONS && sessions[target].active) {
                        write_bytes(&sessions[target].pty, bytes, byte_count);
                    }
                } else if (command_buffer[0] == 'F') {
                    unsigned target = 0;
                    size_t index = 1;
                    while (index < length && command_buffer[index] >= '0' && command_buffer[index] <= '9') {
                        target = target * 10u + (unsigned)(command_buffer[index] - '0');
                        index++;
                    }
                    if (target < PTY_HUB_MAX_SESSIONS && tabs[target].active) {
                        int pane = tab_active_pane(tabs, sessions, target);
                        if (pane >= 0) pending_switch = pane;
                    }
                } else if (command_buffer[0] == 'C') {
                    pending_close = true;
                } else if (command_buffer[0] == 'N') {
                    if (session_broker_available) {
                        TermConfig tab_config = config;
                        tab_config.columns = content_columns;
                        tab_config.rows = content_rows;
                        char inherited_directory[1024];
                        const char *directory = sessions[active_index].fallback_working_directory;
                        if (term_working_directory_copy(terminal, inherited_directory, sizeof(inherited_directory)) != 0) {
                            directory = inherited_directory;
                        }
                        unsigned slot = 0;
                        if (create_new_tab_session(sessions, tabs, &tab_config, &ui_config,
                                                   &session_broker, &pty_hub, directory, NULL, &slot)) {
                            pending_switch = (int)slot;
                        }
                    }
                } else if (command_buffer[0] == 'V' || command_buffer[0] == 'H') {
                    unsigned slot = 0;
                    bool split_ok = split_active_pane(sessions, tabs, active_index, command_buffer[0] == 'V',
                                          &config, &ui_config, &session_broker, &pty_hub,
                                          content_columns, content_rows, &slot);
                    if (split_ok) {
                        pending_switch = (int)slot;
                    }
                } else if (command_buffer[0] == 'P') {
                    unsigned tab_index = active_tab_index(sessions, active_index);
                    int leaf = split_layout_find_leaf(&tabs[tab_index].layout, (int)active_index);
                    if (leaf >= 0) {
                        int next = split_layout_cycle_leaf(&tabs[tab_index].layout, leaf, true);
                        if (split_layout_leaf_valid(&tabs[tab_index].layout, next)) {
                            int pane = tabs[tab_index].layout.nodes[next].pane;
                            if (pane >= 0 && (unsigned)pane != active_index) pending_switch = pane;
                        }
                    }
                } else if (command_buffer[0] == '>' || command_buffer[0] == '<') {
                    bool forward = command_buffer[0] == '>';
                    unsigned current_tab = active_tab_index(sessions, active_index);
                    for (unsigned step = 1; step <= PTY_HUB_MAX_SESSIONS; step++) {
                        unsigned candidate = forward
                            ? (current_tab + step) % PTY_HUB_MAX_SESSIONS
                            : (current_tab + PTY_HUB_MAX_SESSIONS - step) % PTY_HUB_MAX_SESSIONS;
                        if (tabs[candidate].active) {
                            int pane = tab_active_pane(tabs, sessions, candidate);
                            if (pane >= 0) {
                                pending_switch = pane;
                                break;
                            }
                        }
                    }
                }
                dirty = true;
            }
        }
#if defined(__linux__)
        /* idle-time heap trim: when the UI is about to block in
         * SDL_WaitEvent the process is quiescent, so returning free heap
         * pages to the kernel here never costs interactive performance.
         * without this glibc keeps the memory as RSS indefinitely. */
        if (!dirty) {
            uint64_t trim_now = SDL_GetTicks();
            if (trim_now - last_heap_trim_ms > 60000u) {
                malloc_trim(0);
                last_heap_trim_ms = trim_now;
            }
        }
#endif
        SDL_Event event;
        bool have_event;
        Sint32 cache_wait_ms = -1;
        if (presenter.zoom_expiry_ms != 0) {
            uint64_t now = SDL_GetTicks();
            if (now >= presenter.zoom_expiry_ms) {
                term_renderer_end_zoom(&presenter.zoom_cache);
                presenter.zoom_expiry_ms = 0;
            } else {
                cache_wait_ms = (Sint32)(presenter.zoom_expiry_ms - now);
            }
        }
#ifdef NIATEMU_ISOLATED
        if (view_expiry_ms != 0) {
            uint64_t now = SDL_GetTicks();
            if (now >= view_expiry_ms) {
                iso_shim_drop_view();
                view_expiry_ms = 0;
            } else {
                Sint32 wait_ms = (Sint32)(view_expiry_ms - now);
                if (cache_wait_ms < 0 || wait_ms < cache_wait_ms) cache_wait_ms = wait_ms;
            }
        }
#endif
        if (!dirty) {
            have_event = cache_wait_ms < 0 ? SDL_WaitEvent(&event)
                                          : SDL_WaitEventTimeout(&event, cache_wait_ms);
        } else if (last_present_ns != 0) {
            /* Handle incoming events immediately; coalesce presentation. */
            uint64_t now_ns = SDL_GetTicksNS();
            uint64_t due_ns = last_present_ns + frame_interval_ns;
            if (now_ns < due_ns) {
                uint64_t remaining_ns = due_ns - now_ns;
                Sint32 wait_ms = (Sint32)(remaining_ns / 1000000ull);
                have_event = wait_ms > 0 ? SDL_WaitEventTimeout(&event, wait_ms)
                                         : SDL_PollEvent(&event);
                if (!have_event) {
                    /* SDL_WaitEventTimeout is millisecond-granular: sleep the
                       sub-millisecond remainder so frames land on the true
                       60 Hz grid instead of drifting 1-2 ms per frame */
                    uint64_t after_ns = SDL_GetTicksNS();
                    if (after_ns < due_ns) SDL_DelayNS(due_ns - after_ns);
                    have_event = SDL_PollEvent(&event);
                }
            } else {
                have_event = SDL_PollEvent(&event);
            }
        } else {
            have_event = SDL_PollEvent(&event);
        }
        do {
            if (!have_event) {
                break;
            }
            /* SDL3 reports mouse coordinates in logical window units while
               every layout metric here is in device pixels; convert once at
               the dequeue point so all hit-testing stays in pixel space. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wfloat-equal"
            if (g_font_scale != 1.0f) {
#pragma GCC diagnostic pop
                if (event.type == SDL_EVENT_MOUSE_MOTION) {
                    event.motion.x *= g_font_scale;
                    event.motion.y *= g_font_scale;
                } else if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_MOUSE_BUTTON_UP) {
                    event.button.x *= g_font_scale;
                    event.button.y *= g_font_scale;
                } else if (event.type == SDL_EVENT_MOUSE_WHEEL) {
                    event.wheel.mouse_x *= g_font_scale;
                    event.wheel.mouse_y *= g_font_scale;
                }
            }
            if (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_TEXT_INPUT ||
                event.type == SDL_EVENT_TEXT_EDITING || event.type == SDL_EVENT_TEXT_EDITING_CANDIDATES) {
                frame_interval_ns = INPUT_INTERVAL_NS;
                last_text_input_ms = SDL_GetTicks();
                if (!blink_visible) {
                    blink_visible = true;
                    term_renderer_set_blink_visible(renderer, true);
                    dirty = true;
                }
            } else if (event.type == SDL_EVENT_MOUSE_WHEEL ||
                       (event.type == SDL_EVENT_MOUSE_MOTION && tab_drag_pane >= 0)) {
                frame_interval_ns = INPUT_INTERVAL_NS;
            }
            if (event.type == blink_event_type && blink_event_type != 0) {
                /* standard terminal behavior: the cursor stays solidly
                 * visible while the user is typing — blinking must not hide
                 * the position the user is actively editing. resume blink
                 * only after a pause. */
                bool blink_changed = false;
                if (SDL_GetTicks() - last_text_input_ms > 700u) {
                    blink_visible = !blink_visible;
                    blink_changed = true;
                } else if (!blink_visible) {
                    blink_visible = true;
                    blink_changed = true;
                }
                if (blink_changed) {
                    term_renderer_set_blink_visible(renderer, blink_visible);
                    /* only ask for a frame when the phase flip actually
                       affects pixels: a steady cursor with no SGR-5 cells
                       used to wake the compositor and repaint chrome twice
                       a second forever, even on an idle window */
                    if (term_renderer_blink_active(renderer)) {
                        dirty = true;
                    }
                }
            } else if (event.type == SDL_EVENT_QUIT) {
                running = false;
            } else if (event.type == SDL_EVENT_TEXT_INPUT) {
                if (tab_rename.active) {
                    size_t input_length = strlen(event.text.text);
                    if (tab_rename.length + input_length < sizeof(tab_rename.buffer) - 1u) {
                        memcpy(tab_rename.buffer + tab_rename.length, event.text.text, input_length);
                        tab_rename.length += input_length;
                        tab_rename.buffer[tab_rename.length] = '\0';
                    }
                    dirty = true;
                } else if (search.active) {
                    dirty = true;
                    size_t input_length = strlen(event.text.text);
                    if (search.query_length + input_length < sizeof(search.query)) {
                        memcpy(search.query + search.query_length, event.text.text, input_length);
                        search.query_length += input_length;
                        search.query[search.query_length] = '\0';
                        update_search(terminal, &search, &scroll_offset);
                    }
                } else {
                    /* Ordinary text is echoed by the PTY. Presenting the
                       unchanged grid now would delay that echo a frame. */
                    if (ime.active || ime.candidate_count != 0) dirty = true;
                    ime.active = false;
                    ime.text[0] = '\0';
                    ime.candidate_count = 0;
                    if (!vi.active && !ime_key_suppresses_text && (term_modes(terminal) & TERM_MODE_KEYBOARD_LOCKED) == 0) {
                        write_bytes(&pty, event.text.text, strlen(event.text.text));
                    }
                    ime_key_suppresses_text = false;
                }
            } else if (event.type == SDL_EVENT_TEXT_EDITING) {
                const char *editing = event.edit.text != NULL ? event.edit.text : "";
                size_t length = SDL_utf8strlcpy(ime.text, editing, sizeof(ime.text));
                ime.start = event.edit.start;
                ime.length = event.edit.length;
                ime.active = length != 0;
                if (!ime.active) ime.candidate_count = 0;
                dirty = true;
            } else if (event.type == SDL_EVENT_TEXT_EDITING_CANDIDATES) {
                ime.candidate_count = 0;
                int count = event.edit_candidates.num_candidates;
                /* defensive: SDL contracts say non-negative, but a negative
                   value would convert to a huge size_t below and the render
                   loop would read far out of bounds — clamp both ends */
                if (count < 0) count = 0;
                if (count > (int)IME_MAX_CANDIDATES) count = (int)IME_MAX_CANDIDATES;
                for (int i = 0; i < count; i++) {
                    const char *candidate = event.edit_candidates.candidates != NULL ? event.edit_candidates.candidates[i] : NULL;
                    if (candidate == NULL) candidate = "";
                    (void)SDL_utf8strlcpy(ime.candidates[i], candidate, IME_CANDIDATE_CAPACITY);
                }
                ime.candidate_count = (size_t)count;
                ime.selected_candidate = event.edit_candidates.selected_candidate;
                dirty = true;
            } else if (event.type == SDL_EVENT_DROP_FILE || event.type == SDL_EVENT_DROP_TEXT) {
                const char *dropped = event.drop.data;
                if (dropped != NULL && dropped[0] != '\0') {
                    char filtered[1024];
                    size_t used = drop_filter_text(dropped, event.type == SDL_EVENT_DROP_FILE,
                                                   filtered, sizeof(filtered));
                    if (used != 0) {
                        write_bytes(&pty, filtered, used);
                        dirty = true;
                    }
                }
            } else if (event.type == SDL_EVENT_KEY_DOWN) {
                ime_key_suppresses_text = false;
                if (hamburger_menu.active && event.key.key == SDLK_ESCAPE) {
                    hamburger_menu.active = false;
                    dirty = true;
                    have_event = SDL_PollEvent(&event);
                    continue;
                }
                if (hamburger_menu.active && (event.key.key == SDLK_UP || event.key.key == SDLK_DOWN ||
                                              event.key.key == SDLK_RETURN)) {
                    int direction = event.key.key == SDLK_UP ? -1 : 1;
                    if (event.key.key == SDLK_RETURN) {
                        if (hamburger_menu.hover >= 0 && HAMBURGER_ITEMS[hamburger_menu.hover].label != NULL) {
                            UiAction chosen = HAMBURGER_ITEMS[hamburger_menu.hover].action;
                            if (chosen == UI_ACTION_FONT_ZOOM_IN || chosen == UI_ACTION_FONT_ZOOM_OUT ||
                                chosen == UI_ACTION_FONT_ZOOM_RESET) {
                                menu_apply_zoom(window, &presenter, &renderer, &ui_config, sessions, tabs,
                                                &content_columns, &content_rows, chosen);
                                dirty = true;
                            } else {
                                (void)context_menu_push_action(&ui_config, chosen);
                            }
                            /* zoom actions keep the menu open so they can be
                             * repeated without reopening it every step */
                            bool repeatable = chosen == UI_ACTION_FONT_ZOOM_IN ||
                                              chosen == UI_ACTION_FONT_ZOOM_OUT ||
                                              chosen == UI_ACTION_FONT_ZOOM_RESET;
                            if (!repeatable) hamburger_menu.active = false;
                        }
                    } else {
                        int start = hamburger_menu.hover;
                        int next = start;
                        for (unsigned step = 0; step < HAMBURGER_COUNT; step++) {
                            next = (next + direction + (int)HAMBURGER_COUNT) % (int)HAMBURGER_COUNT;
                            if (HAMBURGER_ITEMS[next].label != NULL) break;
                        }
                        (void)start;
                        hamburger_menu.hover = next;
                    }
                    dirty = true;
                    have_event = SDL_PollEvent(&event);
                    continue;
                }
                if (context_menu.active) {
                    context_menu.active = false;
                    dirty = true;
                    if (event.key.key == SDLK_ESCAPE) {
                        have_event = SDL_PollEvent(&event);
                        continue;
                    }
                }
                bool shift = (event.key.mod & SDL_KMOD_SHIFT) != 0;
                uint16_t page = term_rows(terminal) > 1 ? (uint16_t)(term_rows(terminal) - 1) : 1;
                if (settings_overlay.active) {
                    bool settings_handled = true;
                    bool expanded_now = settings_overlay.expanded >= 0 &&
                                        settings_entry_choice_count((unsigned)settings_overlay.expanded) != 0;
                    if (event.key.key == SDLK_ESCAPE) {
                        if (expanded_now) {
                            settings_overlay.expanded = -1;
                        } else {
                            settings_overlay.active = false;
                        }
                    } else if (expanded_now && event.key.key == SDLK_UP) {
                        unsigned count = settings_entry_choice_count((unsigned)settings_overlay.expanded);
                        settings_overlay.expanded_hover = (settings_overlay.expanded_hover + count - 1u) % count;
                    } else if (expanded_now && event.key.key == SDLK_DOWN) {
                        unsigned count = settings_entry_choice_count((unsigned)settings_overlay.expanded);
                        settings_overlay.expanded_hover = (settings_overlay.expanded_hover + 1u) % count;
                    } else if (expanded_now && (event.key.key == SDLK_RETURN || event.key.key == SDLK_SPACE)) {
                        if (settings_apply_choice(&ui_config, (unsigned)settings_overlay.expanded,
                                                  settings_overlay.expanded_hover)) {
                            apply_font_size(window, &presenter, &renderer, &ui_config, sessions, tabs,
                                            &content_columns, &content_rows, ui_config.font_size);
                            g_pad_x = ui_config.window_padding_x;
                            g_pad_y = ui_config.window_padding_y;
                        }
                        /* stays open — escape closes */
                    } else if (!expanded_now && event.key.key == SDLK_UP) {
                        settings_overlay.selected = (settings_overlay.selected + SETTINGS_COUNT - 1u) % SETTINGS_COUNT;
                    } else if (!expanded_now && event.key.key == SDLK_DOWN) {
                        settings_overlay.selected = (settings_overlay.selected + 1u) % SETTINGS_COUNT;
                    } else if (!expanded_now && (event.key.key == SDLK_LEFT || event.key.key == SDLK_RIGHT ||
                               event.key.key == SDLK_RETURN || event.key.key == SDLK_SPACE)) {
                        unsigned choice_count = settings_entry_choice_count(settings_overlay.selected);
                        bool wants_expand = event.key.key == SDLK_RETURN || event.key.key == SDLK_SPACE;
                        if (choice_count != 0 && wants_expand) {
                            /* enumerable entries expand a choice list in place */
                            settings_overlay.expanded = (int)settings_overlay.selected;
                            int cur = settings_entry_current_choice(&ui_config, settings_overlay.selected);
                            settings_overlay.expanded_hover = cur >= 0 ? (unsigned)cur : 0u;
                        } else {
                            bool forward = event.key.key != SDLK_LEFT;
                            if (settings_cycle_entry(&ui_config, settings_overlay.selected, forward)) {
                                apply_font_size(window, &presenter, &renderer, &ui_config, sessions, tabs,
                                                &content_columns, &content_rows, ui_config.font_size);
                                g_pad_x = ui_config.window_padding_x;
                                g_pad_y = ui_config.window_padding_y;
                            }
                        }
                    } else {
                        settings_handled = false;
                    }
                    if (settings_handled) {
                        dirty = true;
                        have_event = SDL_PollEvent(&event);
                        continue;
                    }
                }
                bool ctrl = (event.key.mod & SDL_KMOD_CTRL) != 0;
                bool alt = (event.key.mod & SDL_KMOD_ALT) != 0;
                UiAction key_action = ui_config_action_for_key(&ui_config,
                    normalized_binding_key(event.key.key), ctrl, shift, alt);
                if (event.key.key == MENU_ACTION_SYNTHETIC_KEY &&
                    g_menu_synthetic_action != UI_ACTION_NONE) {
                    key_action = g_menu_synthetic_action;
                    g_menu_synthetic_action = UI_ACTION_NONE;
                }
                if (getenv("NIATEMU_DEBUG_KEYS") != NULL) {
                    fprintf(stderr, "key=%u mod=%u ctrl=%d shift=%d alt=%d action=%d\n",
                            (unsigned)event.key.key, (unsigned)event.key.mod,
                            (int)ctrl, (int)shift, (int)alt, (int)key_action);
                }
                if ((term_modes(terminal) & TERM_MODE_SCROLL_ON_KEYPRESS) != 0 && scroll_offset != 0) {
                    scroll_offset = 0;
                    dirty = true;
                }
                if (g_merge_picker.active) {
                    bool picker_handled = true;
                    if (event.key.key == SDLK_ESCAPE) {
                        g_merge_picker.active = false;
                    } else if (event.key.key >= SDLK_1 && event.key.key <= SDLK_9) {
                        unsigned choice = (unsigned)(event.key.key - SDLK_1);
                        g_merge_picker.active = false;
                        if (choice < g_merge_picker.count) {
                            /* migrate the active tab into the chosen window;
                               execution is deferred to the end of the loop body */
                            unsigned source_tab = active_tab_index(sessions, active_index);
                            int pane = tab_active_pane(tabs, sessions, active_index);
                            if (pane >= 0 && tabs[source_tab].active &&
                                tabs[source_tab].layout.pane_count == 1 &&
                                sessions[pane].active && sessions[pane].pty.master >= 0) {
                                deferred_migration_pane = pane;
                                snprintf(deferred_migration_socket, sizeof(deferred_migration_socket),
                                         "%s", g_merge_picker.sockets[choice]);
                            }
                        }
                    } else {
                        picker_handled = false;
                    }
                    if (picker_handled) {
                        dirty = true;
                        have_event = SDL_PollEvent(&event);
                        continue;
                    }
                }
                if (close_confirm.active) {
                    ime_key_suppresses_text = true;
                    if (event.key.key == SDLK_Y) {
                        close_confirm.active = false;
                        pending_close = true;
                    } else if (event.key.key == SDLK_N || event.key.key == SDLK_ESCAPE) {
                        close_confirm.active = false;
                    }
                    dirty = true;
                } else if (erase_confirm.active) {
                    ime_key_suppresses_text = true;
                    if (event.key.key == SDLK_Y) {
                        erase_confirm.active = false;
                        erase_all_data_now(&session_broker, history_file, session_fd, scrollback_export_fd);
                        snprintf(notification, sizeof(notification), "%s", tr("all data erased"));
                        notification_frames = 24;
                    } else if (event.key.key == SDLK_N || event.key.key == SDLK_ESCAPE) {
                        erase_confirm.active = false;
                    }
                    dirty = true;
                } else if (osc52_prompt.active) {
                    ime_key_suppresses_text = true;
                    if (event.key.key == SDLK_Y) {
                        if ((osc52_prompt.targets & TERM_OSC52_TARGET_CLIPBOARD) != 0) {
                            (void)SDL_SetClipboardText(osc52_prompt.text);
                        }
                        if ((osc52_prompt.targets & TERM_OSC52_TARGET_PRIMARY) != 0) {
                            (void)SDL_SetPrimarySelectionText(osc52_prompt.text);
                        }
                        free(osc52_prompt.text);
                        osc52_prompt.text = NULL;
                        osc52_prompt.active = false;
                    } else if (event.key.key == SDLK_N || event.key.key == SDLK_ESCAPE) {
                        free(osc52_prompt.text);
                        osc52_prompt.text = NULL;
                        osc52_prompt.active = false;
                    }
                    dirty = true;
                } else if (paste_prompt.active) {
                    ime_key_suppresses_text = true;
                    if (event.key.key == SDLK_Y) {
                        paste_text(terminal, &pty, paste_prompt.text);
                        paste_prompt_clear(&paste_prompt);
                    } else if (event.key.key == SDLK_N || event.key.key == SDLK_ESCAPE) {
                        paste_prompt_clear(&paste_prompt);
                    }
                    dirty = true;
                } else if (hyperlink_prompt.active) {
                    ime_key_suppresses_text = true;
                    if (event.key.key == SDLK_Y) {
                        if (!url_broker_open(&url_broker, hyperlink_prompt.uri)) {
                            fprintf(stderr, "unable to open confirmed hyperlink\n");
                        }
                        hyperlink_prompt.active = false;
                    } else if (event.key.key == SDLK_N || event.key.key == SDLK_ESCAPE) {
                        hyperlink_prompt.active = false;
                    }
                    dirty = true;
                } else if (tab_rename.active) {
                    ime_key_suppresses_text = true;
                    uint32_t key = event.key.key;
                    if (key == SDLK_ESCAPE) {
                        tab_rename.active = false;
                    } else if (key == SDLK_BACKSPACE) {
                        if (tab_rename.length > 0) {
                            tab_rename.length--;
                            tab_rename.buffer[tab_rename.length] = '\0';
                        } else {
                            tab_rename.active = false;
                        }
                    } else if (key == SDLK_RETURN || key == SDLK_RETURN2) {
                        unsigned target_tab = tab_rename.tab_index;
                        if (target_tab < PTY_HUB_MAX_SESSIONS && tabs[target_tab].active) {
                            memcpy(tabs[target_tab].custom_title, tab_rename.buffer, sizeof(tabs[target_tab].custom_title) - 1u);
                            tabs[target_tab].custom_title[sizeof(tabs[target_tab].custom_title) - 1u] = '\0';
                        }
                        tab_rename.active = false;
                    }
                    dirty = true;
                } else if (key_action == UI_ACTION_TAB_REOPEN) {
                    /* chrome-style reopen closed tab: fresh shell in the
                       remembered directory, scrollback and title restored */
                    ClosedTabEntry closed;
                    if (!closed_tab_history_pop(&closed)) {
                        fprintf(stderr, "no recently closed tab to reopen\n");
                    } else {
                        TermConfig tab_config = config;
                        tab_config.columns = content_columns;
                        tab_config.rows = content_rows;
                        const char *directory = closed.working_directory[0] != '\0'
                            ? closed.working_directory
                            : sessions[active_index].fallback_working_directory;
                        unsigned slot = 0;
                        if (create_new_tab_session(sessions, tabs, &tab_config, &ui_config,
                                                   &session_broker, &pty_hub, directory, NULL, &slot)) {
                            if (closed.scrollback_length != 0) {
                                WorkspacePaneSnapshot replay;
                                memset(&replay, 0, sizeof(replay));
                                replay.scrollback_length = closed.scrollback_length;
                                memcpy(replay.scrollback, closed.scrollback, closed.scrollback_length);
                                workspace_replay_scrollback(sessions[slot].terminal, &replay);
                            }
                            session_restore_title(&sessions[slot], closed.title);
                            unsigned reopened_tab = active_tab_index(sessions, slot);
                            if (reopened_tab < PTY_HUB_MAX_SESSIONS && closed.renamed && closed.title[0] != '\0') {
                                snprintf(tabs[reopened_tab].custom_title, sizeof(tabs[reopened_tab].custom_title),
                                         "%.63s", closed.title);
                            }
                            pending_switch = (int)slot;
                        } else {
                            fprintf(stderr, "failed to reopen closed tab\n");
                        }
                    }
                } else if (key_action == UI_ACTION_CRASH_LOG_VIEW) {
                    /* open the most recent crash log in a fresh tab: the
                       terminal itself is the viewer, so no external tool
                       is needed and the log cannot be missed */
                    const char *state_home = getenv("XDG_STATE_HOME");
                    char view_command[4608];
                    /* the spawn path already wraps the command in sh -c,
                       so pass the pipeline directly */
                    if (state_home != NULL && state_home[0] != '\0') {
                        snprintf(view_command, sizeof(view_command),
                                 "cat \"%s/niatemu/crashes/last-crash.log\" 2>/dev/null || echo \"no crash log recorded\"; echo; echo \"(crash log directory: %s/niatemu/crashes)\"; exec sh",
                                 state_home, state_home);
                    } else {
                        snprintf(view_command, sizeof(view_command),
                                 "cat \"$HOME/.local/state/niatemu/crashes/last-crash.log\" 2>/dev/null || echo \"no crash log recorded\"; echo; echo \"(crash log directory: $HOME/.local/state/niatemu/crashes)\"; exec sh");
                    }
                    TermConfig tab_config = config;
                    tab_config.columns = content_columns;
                    tab_config.rows = content_rows;
                    unsigned slot = 0;
                    if (!create_new_tab_session(sessions, tabs, &tab_config, &ui_config,
                                                &session_broker, &pty_hub, NULL, view_command, &slot)) {
                        fprintf(stderr, "failed to open crash log tab\n");
                    } else {
                        pending_switch = (int)slot;
                    }
                } else if (key_action == UI_ACTION_ERASE_ALL_DATA) {
                    erase_confirm.active = true;
                    dirty = true;
                } else if (key_action == UI_ACTION_TAB_RENAME) {
                    unsigned tab_index = active_tab_index(sessions, active_index);
                    tab_rename.active = true;
                    tab_rename.tab_index = tab_index;
                    memcpy(tab_rename.buffer, tabs[tab_index].custom_title, sizeof(tab_rename.buffer) - 1u);
                    tab_rename.buffer[sizeof(tab_rename.buffer) - 1u] = '\0';
                    tab_rename.length = strlen(tab_rename.buffer);
                    ime_key_suppresses_text = true;
                    dirty = true;
                } else if (key_action == UI_ACTION_UNICODE_INPUT) {
                    unicode_input.active = true;
                    unicode_input.value = 0;
                    unicode_input.digits = 0;
                    ime_key_suppresses_text = true;
                    dirty = true;
                } else if (unicode_input.active) {
                    ime_key_suppresses_text = true;
                    uint32_t key = event.key.key;
                    if (key == SDLK_ESCAPE) {
                        unicode_input.active = false;
                    } else if (key == SDLK_BACKSPACE) {
                        if (unicode_input.digits > 0) {
                            unicode_input.digits--;
                            unicode_input.value >>= 4;
                        } else {
                            unicode_input.active = false;
                        }
                    } else if (key == SDLK_RETURN || key == SDLK_RETURN2 || key == SDLK_SPACE) {
                        if (unicode_input.digits > 0 && unicode_input.value <= 0x10ffffu &&
                            !(unicode_input.value >= 0xd800u && unicode_input.value <= 0xdfffu)) {
                            uint8_t encoded[4];
                            size_t length = 0;
                            uint32_t scalar = unicode_input.value;
                            if (scalar < 0x80u) {
                                encoded[length++] = (uint8_t)scalar;
                            } else if (scalar < 0x800u) {
                                encoded[length++] = (uint8_t)(0xc0u | (scalar >> 6));
                                encoded[length++] = (uint8_t)(0x80u | (scalar & 0x3fu));
                            } else if (scalar < 0x10000u) {
                                encoded[length++] = (uint8_t)(0xe0u | (scalar >> 12));
                                encoded[length++] = (uint8_t)(0x80u | ((scalar >> 6) & 0x3fu));
                                encoded[length++] = (uint8_t)(0x80u | (scalar & 0x3fu));
                            } else {
                                encoded[length++] = (uint8_t)(0xf0u | (scalar >> 18));
                                encoded[length++] = (uint8_t)(0x80u | ((scalar >> 12) & 0x3fu));
                                encoded[length++] = (uint8_t)(0x80u | ((scalar >> 6) & 0x3fu));
                                encoded[length++] = (uint8_t)(0x80u | (scalar & 0x3fu));
                            }
                            write_bytes(&pty, encoded, length);
                        }
                        unicode_input.active = false;
                    } else {
                        unsigned digit = 16;
                        if (key >= SDLK_0 && key <= SDLK_9) digit = (unsigned)(key - SDLK_0);
                        else if (key >= SDLK_A && key <= SDLK_F) digit = (unsigned)(key - SDLK_A) + 10u;
                        if (digit < 16 && unicode_input.digits < 6) {
                            unicode_input.value = (unicode_input.value << 4) | digit;
                            unicode_input.digits++;
                        }
                    }
                    dirty = true;
                } else if (key_action == UI_ACTION_URL_HINTS) {
                    url_hints_scan(terminal, scroll_offset, &url_hints);
                    dirty = true;
                } else if (url_hints.active) {
                    ime_key_suppresses_text = true;
                    if (event.key.key == SDLK_ESCAPE) {
                        url_hints.active = false;
                    } else if (event.key.key >= 'a' && event.key.key < (uint32_t)('a' + url_hints.count)) {
                        /* same confirmation path as ctrl-click: the displayed
                           text and the OSC8 target can differ, so opening
                           must never be a single keystroke */
                        unsigned index = (unsigned)(event.key.key - 'a');
                        const char *uri = url_hints.entries[index].uri;
                        size_t length = strlen(uri);
                        if (length >= sizeof(hyperlink_prompt.uri)) length = sizeof(hyperlink_prompt.uri) - 1u;
                        memcpy(hyperlink_prompt.uri, uri, length);
                        hyperlink_prompt.uri[length] = '\0';
                        hyperlink_prompt.active = true;
                        url_hints.active = false;
                    }
                    dirty = true;
                } else if (key_action == UI_ACTION_VI_TOGGLE) {
                    vi.active = !vi.active;
                    vi.selecting = false;
                    if (vi.active) {
                        TermCellPoint cursor = term_cursor(terminal);
                        vi.row = term_scrollback_count(terminal) + cursor.row;
                        vi.column = cursor.column;
                        selection.active = false;
                        selection.dragging = false;
                    }
                    dirty = true;
                } else if (key_action == UI_ACTION_SEARCH_TOGGLE) {
                    search.active = !search.active;
                    if (!search.active) {
                        search_clear(&search);
                    }
                    dirty = true;
                } else if (search.active) {
                    if (event.key.key == SDLK_ESCAPE) {
                        search.active = false;
                        search_clear(&search);
                    } else if (event.key.key == SDLK_BACKSPACE) {
                        search_backspace(&search);
                        update_search(terminal, &search, &scroll_offset);
                    } else if (ctrl && event.key.key == SDLK_U) {
                        search_clear(&search);
                    } else if (event.key.key == SDLK_RETURN || event.key.key == SDLK_RETURN2) {
                        update_search_direction(terminal, &search, &scroll_offset, true, !shift);
                    }
                    dirty = true;
                } else if (key_action == UI_ACTION_NEW_WINDOW) {
                    if (!session_broker_available) {
                        fprintf(stderr, "session broker unavailable; cannot create window\n");
                    } else {
                        char executable_path[1024];
                        ssize_t path_length = readlink("/proc/self/exe", executable_path, sizeof(executable_path) - 1u);
                        if (path_length <= 0) {
                            fprintf(stderr, "cannot resolve executable path for new window\n");
                        } else {
                            executable_path[path_length] = '\0';
                            if (!session_broker_spawn_window(&session_broker, executable_path)) {
                                fprintf(stderr, "failed to spawn new window\n");
                            }
                        }
                    }
                } else if (key_action == UI_ACTION_TAB_DETACH) {
                    /* browser-style move-tab-to-new-window: serialize the tab,
                       pass the live PTY master fd to a freshly spawned window,
                       and drop the local copy without disturbing the shell */
                    unsigned source_tab = active_tab_index(sessions, active_index);
                    int pane = tab_active_pane(tabs, sessions, active_index);
                    unsigned tab_count = 0;
                    for (unsigned scan = 0; scan < PTY_HUB_MAX_SESSIONS; scan++) {
                        if (tabs[scan].active) tab_count++;
                    }
                    if (pane < 0 || !tabs[source_tab].active || tabs[source_tab].layout.pane_count > 1) {
                        fprintf(stderr, "tab detach supports single-pane tabs\n");
                    } else if (!sessions[pane].active || sessions[pane].pty.master < 0) {
                        fprintf(stderr, "no live session to detach\n");
                    } else {
                        WorkspaceSnapshot migration;
                        workspace_snapshot_init(&migration);
                        migration.tabs[0].present = true;
                        migration.tabs[0].slot = 0;
                        migration.panes[0].present = true;
                        migration.panes[0].tab_slot = 0;
                        migration.panes[0].pane_index = 0;
                        char osc7_directory[1024];
                        if (term_working_directory_copy(sessions[pane].terminal, osc7_directory, sizeof(osc7_directory)) != 0) {
                            snprintf(migration.panes[0].working_directory, sizeof(migration.panes[0].working_directory),
                                     "%s", osc7_directory);
                        } else {
                            snprintf(migration.panes[0].working_directory, sizeof(migration.panes[0].working_directory),
                                     "%s", sessions[pane].fallback_working_directory);
                        }
                        workspace_capture_scrollback(sessions[pane].terminal, &migration.panes[0]);
                        snprintf(migration.tabs[0].title, sizeof(migration.tabs[0].title), "%s",
                                 term_title(sessions[pane].terminal));

                        /* the sandboxed process cannot create files, so the
                           snapshot is serialized in memory and handed to the
                           broker, which writes the handoff file itself */
                        size_t blob_capacity = 65536u + WORKSPACE_SCROLLBACK_CAPACITY * 2u;
                        char *state_blob = malloc(blob_capacity);
                        size_t state_length = state_blob != NULL
                            ? workspace_snapshot_serialize(&migration, state_blob, blob_capacity) : 0;
                        if (state_length == 0) {
                            free(state_blob);
                            fprintf(stderr, "failed to serialize tab state for detach\n");
                        } else {
                            char executable_path[1024];
                            ssize_t path_length = readlink("/proc/self/exe", executable_path, sizeof(executable_path) - 1u);
                            if (path_length <= 0) {
                                fprintf(stderr, "cannot resolve executable path for detach\n");
                            } else {
                                executable_path[path_length] = '\0';
                                /* the sandboxed terminal process cannot fork+exec
                                   itself; the broker (outside the sandbox) performs
                                   the spawn and fd transfer */
                                bool spawned_detach = false;
#ifdef NIATEMU_ISOLATED
                                int iso_control = -1, iso_shm = -1;
                                pid_t iso_child = -1;
                                uint16_t iso_cols = 0, iso_rows = 0;
                                if (iso_shim_begin_handoff(sessions[pane].terminal, &iso_control, &iso_shm,
                                                           &iso_child, &iso_cols, &iso_rows)) {
                                    size_t wrapped_length = 0;
                                    char *wrapped = iso_handoff_wrap(state_blob, state_length, iso_child,
                                                                     iso_cols, iso_rows, &wrapped_length);
                                    if (wrapped != NULL) {
                                        spawned_detach = session_broker_available &&
                                            session_broker_spawn_detached_window_iso(&session_broker, executable_path,
                                                                                     wrapped, wrapped_length,
                                                                                     iso_control, iso_shm);
                                        free(wrapped);
                                    }
                                    iso_shim_finish_handoff(sessions[pane].terminal, spawned_detach);
                                }
#else
                                spawned_detach = session_broker_available &&
                                    session_broker_spawn_detached_window(&session_broker, executable_path,
                                                                         state_blob, state_length,
                                                                         sessions[pane].pty.master);
#endif
                                free(state_blob);
                                if (spawned_detach) {
                                    /* the new window owns the master now; drop our copy
                                       without SIGHUP — the shell never notices */
                                    terminal_session_release_ownership(&sessions[pane], &pty_hub);
                                    tabs[source_tab].active = false;
                                    tabs[source_tab].layout.pane_count = 0;
                                    if (tab_count <= 1) {
                                        running = false;
                                    } else {
                                        /* resolve the replacement immediately,
                                           not via pending_switch at iteration
                                           end: the render in this same iteration
                                           would otherwise run with active_index
                                           still pointing at the released
                                           session — painting an empty frame
                                           that consumes the row damage and
                                           leaves the window black until the
                                           next repaint-worthy event. the cached
                                           terminal/pty/ui locals must be
                                           refreshed too — they still point at
                                           the freed session otherwise */
                                        int detach_replacement = -1;
                                        for (unsigned scan = 0; scan < PTY_HUB_MAX_SESSIONS; scan++) {
                                            if (tabs[scan].active) {
                                                int next_pane = tab_active_pane(tabs, sessions, scan);
                                                if (next_pane >= 0) {
                                                    detach_replacement = next_pane;
                                                    break;
                                                }
                                            }
                                        }
                                        if (detach_replacement >= 0 &&
                                            (unsigned)detach_replacement != active_index) {
                                            active_index = (unsigned)detach_replacement;
                                            terminal = sessions[active_index].terminal;
                                            pty = sessions[active_index].pty;
                                            ui = sessions[active_index].ui;
                                            sync_session_presentation(&presenter, window, renderer,
                                                                      sessions[active_index].terminal,
                                                                      content_columns, content_rows);
                                            term_renderer_invalidate(renderer);
                                        }
                                    }
                                } else {
                                    fprintf(stderr, "broker failed to spawn detached window\n");
                                }
                            }
                        }
                    }
                } else if (key_action == UI_ACTION_TAB_MERGE) {
                    /* browser-style move-tab-into-existing-window */
                    unsigned source_tab = active_tab_index(sessions, active_index);
                    int pane = tab_active_pane(tabs, sessions, active_index);
                    if (pane < 0 || !tabs[source_tab].active || tabs[source_tab].layout.pane_count > 1) {
                        fprintf(stderr, "tab merge supports single-pane tabs\n");
                    } else {
                        unsigned found = merge_picker_enumerate(&g_merge_picker, &session_broker, control_server.socket_path);
                        if (found == 0) {
                            fprintf(stderr, "no other window to merge into\n");
                        } else if (found == 1) {
                            /* single target: migrate directly without a picker */
                            char single_target[256];
                            snprintf(single_target, sizeof(single_target), "%s", g_merge_picker.sockets[0]);
                            if (sessions[pane].active && sessions[pane].pty.master >= 0) {
                                deferred_migration_pane = pane;
                                snprintf(deferred_migration_socket, sizeof(deferred_migration_socket),
                                         "%s", single_target);
                            }
                        } else {
                            g_merge_picker.active = true;
                            g_merge_picker.hover = -1;
                            dirty = true;
                        }
                    }
                } else if (key_action == UI_ACTION_NEW_TAB) {
                    if (!session_broker_available) {
                        fprintf(stderr, "session broker unavailable; cannot create tab\n");
                    } else {
                        TermConfig tab_config = config;
                        tab_config.columns = content_columns;
                        tab_config.rows = content_rows;
                        char inherited_directory[1024];
                        const char *directory = sessions[active_index].fallback_working_directory;
                        if (term_working_directory_copy(terminal, inherited_directory, sizeof(inherited_directory)) != 0) {
                            directory = inherited_directory;
                        }
                        unsigned slot = 0;
                        if (create_new_tab_session(sessions, tabs, &tab_config, &ui_config,
                                                   &session_broker, &pty_hub, directory, NULL, &slot)) {
                            pending_switch = (int)slot;
                        } else {
                            fprintf(stderr, "maximum tab count reached or spawn failed\n");
                        }
                    }
                } else if (key_action == UI_ACTION_CLOSE_TAB) {
                    if (close_needs_confirmation(&pty)) {
                        close_confirm.active = true;
                        dirty = true;
                    } else {
                        pending_close = true;
                    }
                } else if (ctrl && shift && event.key.key >= SDLK_1 && event.key.key <= SDLK_8) {
                    /* select by visible ordinal position, not array index:
                       the strip renumbers tabs contiguously, and indexing
                       the sparse array directly made ctrl+shift+1 a dead key
                       whenever the first slot was empty after a close or
                       detach */
                    unsigned wanted = (unsigned)(event.key.key - SDLK_1);
                    unsigned ordinal = 0;
                    for (unsigned candidate = 0; candidate < PTY_HUB_MAX_SESSIONS; candidate++) {
                        if (!tabs[candidate].active) continue;
                        if (ordinal == wanted) {
                            int pane = tab_active_pane(tabs, sessions, candidate);
                            if (pane >= 0) pending_switch = pane;
                            break;
                        }
                        ordinal++;
                    }
                } else if (key_action == UI_ACTION_FULLSCREEN_TOGGLE) {
                    /* toggle the app's own target state, not the sdl flags:
                       the wm transition is asynchronous, so the flags still
                       describe the previous state while a transition is in
                       flight — reading them here would re-apply the ongoing
                       transition instead of reversing it, and a quick double
                       toggle would end where it started but desynchronized */
                    window_fullscreen_target = !window_fullscreen_target;
                    if (!SDL_SetWindowFullscreen(window, window_fullscreen_target)) {
                        fprintf(stderr, "failed to toggle fullscreen: %s\n", SDL_GetError());
                        window_fullscreen_target = !window_fullscreen_target;
                    } else {
                        /* the wm applies fullscreen asynchronously; without
                           synchronization a fast second toggle can land while
                           the first transition is still in flight and get
                           coalesced away by the windowing layer, leaving the
                           target state and the real state disagreed forever.
                           the toggle is a rare deliberate action, so the few
                           milliseconds of sync cost nothing */
                        (void)SDL_SyncWindow(window);
                    }
                } else if (key_action == UI_ACTION_FONT_ZOOM_IN || key_action == UI_ACTION_FONT_ZOOM_OUT ||
                           key_action == UI_ACTION_FONT_ZOOM_RESET) {
                    unsigned new_size = ui_config.font_size;
                    if (key_action == UI_ACTION_FONT_ZOOM_IN) new_size++;
                    else if (key_action == UI_ACTION_FONT_ZOOM_OUT) new_size--;
                    else new_size = g_initial_font_size != 0 ? g_initial_font_size : 14;
                    if (!apply_font_size(window, &presenter, &renderer, &ui_config, sessions, tabs, &content_columns, &content_rows, new_size)) {
                        fprintf(stderr, "failed to change terminal font size\n");
                    }
                    dirty = true;
                } else if (key_action == UI_ACTION_SPLIT_RIGHT || key_action == UI_ACTION_SPLIT_DOWN) {
                    unsigned slot = 0;
                    if (split_active_pane(sessions, tabs, active_index, key_action == UI_ACTION_SPLIT_RIGHT,
                                          &config, &ui_config, &session_broker, &pty_hub,
                                          content_columns, content_rows, &slot)) {
                        pending_switch = (int)slot;
                        dirty = true;
                    } else {
                        fprintf(stderr, "cannot split pane\n");
                    }
                } else if (key_action == UI_ACTION_ZOOM_TOGGLE) {
                    unsigned tab_index = active_tab_index(sessions, active_index);
                    int leaf = split_layout_find_leaf(&tabs[tab_index].layout, (int)active_index);
                    if (leaf >= 0) {
                        tabs[tab_index].layout.zoomed_leaf =
                            tabs[tab_index].layout.zoomed_leaf == leaf ? -1 : leaf;
                        sync_tab_layout(tabs, tab_index, sessions, content_columns, content_rows);
                    }
                    dirty = true;
                } else if (key_action == UI_ACTION_FOCUS_NEXT_PANE ||
                           key_action == UI_ACTION_FOCUS_PANE_LEFT || key_action == UI_ACTION_FOCUS_PANE_RIGHT ||
                           key_action == UI_ACTION_FOCUS_PANE_UP || key_action == UI_ACTION_FOCUS_PANE_DOWN) {
                    unsigned tab_index = active_tab_index(sessions, active_index);
                    int leaf = split_layout_find_leaf(&tabs[tab_index].layout, (int)active_index);
                    if (leaf >= 0) {
                        int dx = key_action == UI_ACTION_FOCUS_PANE_LEFT ? -1 : key_action == UI_ACTION_FOCUS_PANE_RIGHT ? 1 : 0;
                        int dy = key_action == UI_ACTION_FOCUS_PANE_UP ? -1 : key_action == UI_ACTION_FOCUS_PANE_DOWN ? 1 : 0;
                        int next = key_action == UI_ACTION_FOCUS_NEXT_PANE
                            ? split_layout_cycle_leaf(&tabs[tab_index].layout, leaf, true)
                            : split_layout_directional_leaf(&tabs[tab_index].layout, leaf, dx, dy);
                        if (split_layout_leaf_valid(&tabs[tab_index].layout, next)) {
                            int pane = tabs[tab_index].layout.nodes[next].pane;
                            if (pane >= 0 && (unsigned)pane != active_index) pending_switch = pane;
                        }
                    }
                } else if (key_action == UI_ACTION_RESIZE_PANE_WIDER || key_action == UI_ACTION_RESIZE_PANE_NARROWER ||
                           key_action == UI_ACTION_RESIZE_PANE_TALLER || key_action == UI_ACTION_RESIZE_PANE_SHORTER) {
                    unsigned tab_index = active_tab_index(sessions, active_index);
                    int leaf = split_layout_find_leaf(&tabs[tab_index].layout, (int)active_index);
                    bool width = key_action == UI_ACTION_RESIZE_PANE_WIDER || key_action == UI_ACTION_RESIZE_PANE_NARROWER;
                    int delta = (key_action == UI_ACTION_RESIZE_PANE_WIDER || key_action == UI_ACTION_RESIZE_PANE_TALLER) ? 5 : -5;
                    if (leaf >= 0 && split_layout_adjust_ratio(&tabs[tab_index].layout, leaf, width, delta)) {
                        sync_tab_layout(tabs, tab_index, sessions, content_columns, content_rows);
                        dirty = true;
                    }
                } else if (key_action == UI_ACTION_QUAKE_TOGGLE) {
                    static bool quake_hidden = false;
                    if (quake_hidden) {
                        (void)SDL_ShowWindow(window);
                        (void)SDL_RaiseWindow(window);
                        quake_hidden = false;
                    } else {
                        (void)SDL_HideWindow(window);
                        quake_hidden = true;
                    }
                } else if (key_action == UI_ACTION_SETTINGS_TOGGLE) {
                    settings_overlay.active = !settings_overlay.active;
                    dirty = true;
                } else if (key_action == UI_ACTION_PROFILE_NEXT) {
                    if (ui_config.profile_count > 0) {
                        g_profile_index = (g_profile_index + 1u) % ui_config.profile_count;
                        const UiProfile *profile = &ui_config.profiles[g_profile_index];
                        if (profile->font_size >= 6u) ui_config.font_size = profile->font_size;
                        if (profile->has_colors) {
                            memcpy(ui_config.foreground, profile->foreground, sizeof(ui_config.foreground));
                            memcpy(ui_config.background, profile->background, sizeof(ui_config.background));
                            memcpy(ui_config.palette, profile->palette, sizeof(ui_config.palette));
                        }
                        apply_font_size(window, &presenter, &renderer, &ui_config, sessions, tabs,
                                        &content_columns, &content_rows, ui_config.font_size);
                        snprintf(notification, sizeof(notification), "profile: %s", profile->name);
                        notification_frames = 24;
                        dirty = true;
                    }
                } else if (key_action == UI_ACTION_THEME_TOGGLE) {
                    for (unsigned channel = 0; channel < 3; channel++) {
                        uint8_t swap = ui_config.foreground[channel];
                        ui_config.foreground[channel] = ui_config.background[channel];
                        ui_config.background[channel] = swap;
                    }
                    apply_font_size(window, &presenter, &renderer, &ui_config, sessions, tabs,
                                    &content_columns, &content_rows, ui_config.font_size);
                    dirty = true;
                } else if (key_action == UI_ACTION_CONTRAST_CYCLE) {
                    unsigned current = ui_config.minimum_contrast_x10;
                    ui_config.minimum_contrast_x10 = current <= 10u ? 45u : current <= 45u ? 70u : 10u;
                    apply_font_size(window, &presenter, &renderer, &ui_config, sessions, tabs,
                                    &content_columns, &content_rows, ui_config.font_size);
                    dirty = true;
                } else if (key_action == UI_ACTION_MOVE_TAB_LEFT || key_action == UI_ACTION_MOVE_TAB_RIGHT) {
                    bool forward = key_action == UI_ACTION_MOVE_TAB_RIGHT;
                    unsigned current_tab = active_tab_index(sessions, active_index);
                    for (unsigned step = 1; step <= PTY_HUB_MAX_SESSIONS; step++) {
                        unsigned candidate = forward
                            ? (current_tab + step) % PTY_HUB_MAX_SESSIONS
                            : (current_tab + PTY_HUB_MAX_SESSIONS - step) % PTY_HUB_MAX_SESSIONS;
                        if (tabs[candidate].active) {
                            TerminalTab temporary = tabs[current_tab];
                            tabs[current_tab] = tabs[candidate];
                            tabs[candidate] = temporary;
                            tab_anim_swap(current_tab, candidate);
                            reindex_tab_sessions(tabs, sessions);
                            pending_switch = (int)active_index;
                            dirty = true;
                            break;
                        }
                    }
                } else if (((ctrl && shift && (event.key.key == SDLK_RIGHT || event.key.key == SDLK_LEFT)) || key_action == UI_ACTION_NEXT_TAB || key_action == UI_ACTION_PREVIOUS_TAB)) {
                    bool forward = key_action == UI_ACTION_NEXT_TAB ||
                                  (key_action != UI_ACTION_PREVIOUS_TAB && event.key.key == SDLK_RIGHT);
                    unsigned current_tab = active_tab_index(sessions, active_index);
                    for (unsigned step = 1; step <= PTY_HUB_MAX_SESSIONS; step++) {
                        unsigned candidate = forward
                            ? (current_tab + step) % PTY_HUB_MAX_SESSIONS
                            : (current_tab + PTY_HUB_MAX_SESSIONS - step) % PTY_HUB_MAX_SESSIONS;
                        if (tabs[candidate].active) {
                            int pane = tab_active_pane(tabs, sessions, candidate);
                            if (pane >= 0) {
                                pending_switch = pane;
                                break;
                            }
                        }
                    }
                } else if (vi.active) {
                    ime_key_suppresses_text = true;
                    if (event.key.key == SDLK_ESCAPE) {
                        vi.active = false;
                        vi.selecting = false;
                    } else if (event.key.key == SDLK_H) {
                        vi_move(terminal, &vi, &selection, 0, -1, &scroll_offset, &dirty);
                    } else if (event.key.key == SDLK_L) {
                        vi_move(terminal, &vi, &selection, 0, 1, &scroll_offset, &dirty);
                    } else if (event.key.key == SDLK_J) {
                        vi_move(terminal, &vi, &selection, 1, 0, &scroll_offset, &dirty);
                    } else if (event.key.key == SDLK_K) {
                        vi_move(terminal, &vi, &selection, -1, 0, &scroll_offset, &dirty);
                    } else if (event.key.key == SDLK_HOME) {
                        vi.row = 0;
                        vi_scroll_to_row(terminal, &vi, &scroll_offset);
                    } else if (event.key.key == SDLK_END) {
                        vi.row = logical_row_count(terminal) - 1u;
                        vi_scroll_to_row(terminal, &vi, &scroll_offset);
                    } else if (event.key.key == SDLK_V) {
                        if (!vi.selecting) {
                            vi.selecting = true;
                            selection.active = true;
                            selection.dragging = false;
                            selection.anchor_row = vi.row;
                            selection.anchor_column = vi.column;
                            selection.current_row = vi.row;
                            selection.current_column = vi.column;
                        } else {
                            vi.selecting = false;
                        }
                    } else if (event.key.key == SDLK_Y) {
                        if (vi.selecting || selection.active) {
                            selection.current_row = vi.row;
                            selection.current_column = vi.column;
                            selection_finish(&selection, terminal, scroll_offset, ui_config.copy_on_select);
                        }
                        vi.selecting = false;
                    } else if (event.key.key == SDLK_SLASH) {
                        search.active = true;
                    }
                    dirty = true;
                } else if (key_action == UI_ACTION_PROMPT_PREVIOUS) {
                    jump_prompt(terminal, &scroll_offset, true, &dirty);
                } else if (key_action == UI_ACTION_PROMPT_NEXT) {
                    jump_prompt(terminal, &scroll_offset, false, &dirty);
                } else if (key_action == UI_ACTION_COPY_LAST_COMMAND_OUTPUT) {
                    uint32_t output_start = 0;
                    uint32_t output_end = 0;
                    if (term_last_command_output_range(terminal, &output_start, &output_end)) {
                        size_t required = term_logical_copy_text(terminal, output_start, 0, output_end,
                                                                 (uint16_t)(term_columns(terminal) - 1u), NULL, 0);
                        if (required < MAX_SELECTION_COPY_BYTES) {
                            char *text = malloc(required + 1u);
                            if (text != NULL) {
                                (void)term_logical_copy_text(terminal, output_start, 0, output_end,
                                                             (uint16_t)(term_columns(terminal) - 1u),
                                                             (uint8_t *)text, required + 1u);
                                if (!SDL_SetClipboardText(text)) {
                                    fprintf(stderr, "failed to copy command output: %s\n", SDL_GetError());
                                }
                                free(text);
                            }
                        }
                    }
                } else if (key_action == UI_ACTION_COPY) {
                    if (selection.text != NULL) (void)SDL_SetClipboardText(selection.text);
                } else if (key_action == UI_ACTION_PASTE) {
                    paste_clipboard(terminal, &pty, &paste_prompt, ui_config.paste_multiline_mode);
                } else if (key_action == UI_ACTION_SCROLLBACK_PAGER) {
                    if (!export_scrollback_lines(terminal, scrollback_export_fd)) {
                        fprintf(stderr, "failed to export scrollback for pager\n");
                    } else {
                        char quoted_path[1024];
                        char command[512];
                        unsigned slot = 0;
                        if (!shell_quote_single(scrollback_export_path, quoted_path, sizeof(quoted_path)) ||
                            snprintf(command, sizeof(command), "%s -- %s", ui_config.pager, quoted_path) >= (int)sizeof(command)) {
                            fprintf(stderr, "scrollback pager command is too long\n");
                        } else {
                            TermConfig tab_config = config;
                            tab_config.columns = content_columns;
                            tab_config.rows = content_rows;
                            if (create_new_tab_session(sessions, tabs, &tab_config, &ui_config,
                                                       &session_broker, &pty_hub,
                                                       sessions[active_index].fallback_working_directory,
                                                       command, &slot)) {
                                pending_switch = (int)slot;
                            } else {
                                fprintf(stderr, "failed to open scrollback pager\n");
                            }
                        }
                    }
                } else if (shift && event.key.key == SDLK_PAGEUP && term_screen(terminal) == TERM_SCREEN_NORMAL) {
                    uint16_t maximum = term_scrollback_count(terminal);
                    scroll_offset = (uint16_t)(scroll_offset + page > maximum ? maximum : scroll_offset + page);
                    dirty = true;
                } else if (shift && event.key.key == SDLK_PAGEDOWN) {
                    scroll_offset = scroll_offset > page ? (uint16_t)(scroll_offset - page) : 0;
                    dirty = true;
                } else if ((term_modes(terminal) & TERM_MODE_KEYBOARD_LOCKED) == 0) {
                    (void)write_key(terminal, &pty, &event.key, &ime_key_suppresses_text);
                } else {
                    ime_key_suppresses_text = true;
                }
            } else if (event.type == SDL_EVENT_KEY_UP) {
                if ((term_kitty_keyboard_flags(terminal) & 2u) != 0) {
                    bool ignored = false;
                    (void)write_kitty_key(terminal, &pty, &event.key, &ignored);
                }
            } else if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                unsigned mode = mouse_reporting_modes(terminal);
                bool shift_override = (SDL_GetModState() & SDL_KMOD_SHIFT) != 0;
                if (settings_overlay.active && event.button.button == SDL_BUTTON_LEFT) {
                    /* settings overlay mouse support: rows select/expand,
                     * choice items apply, outside clicks dismiss */
                    int mw = 420;
                    int rh = 26;
                    int hh = 40;
                    int th = hh + (int)SETTINGS_COUNT * rh + 10;
                    if (mw > term_renderer_pixel_width(renderer)) mw = term_renderer_pixel_width(renderer);
                    int mx = (term_renderer_pixel_width(renderer) - mw) / 2;
                    int my = (term_renderer_pixel_height(renderer) - th) / 2;
                    if (mx < 0) mx = 0;
                    if (my < 0) my = 0;
                    int cx = (int)event.button.x;
                    int cy = (int)event.button.y;
                    bool consumed = true;
                    bool expanded_now = settings_overlay.expanded >= 0 &&
                                        settings_entry_choice_count((unsigned)settings_overlay.expanded) != 0;
                    if (expanded_now) {
                        unsigned cc = settings_entry_choice_count((unsigned)settings_overlay.expanded);
                        int lrh = 24;
                        int lx = 0;
                        int ly = 0;
                        int lw = 0;
                        int lh = 0;
                        settings_popup_geometry(term_renderer_pixel_width(renderer), term_renderer_pixel_height(renderer),
                                                mx, my, mw, hh, rh, th,
                                                settings_overlay.expanded, cc, &lx, &ly, &lw, &lh);
                        if (cx >= lx && cx < lx + lw && cy >= ly && cy < ly + lh) {
                            unsigned item = (unsigned)(cy - ly - 4) / (unsigned)lrh;
                            if (item < cc) {
                                if (settings_apply_choice(&ui_config, (unsigned)settings_overlay.expanded, item)) {
                                    apply_font_size(window, &presenter, &renderer, &ui_config, sessions, tabs,
                                                    &content_columns, &content_rows, ui_config.font_size);
                                    g_pad_x = ui_config.window_padding_x;
                                    g_pad_y = ui_config.window_padding_y;
                                }
                                /* stay open: the user picks several values in a row
                                 * far more often than they need the list dismissed
                                 * instantly — escape, the same row, or an outside
                                 * click closes it instead */
                                settings_overlay.expanded_hover = item;
                            }
                        } else if (cx >= mx && cx < mx + mw && cy >= my + hh && cy < my + th) {
                            unsigned row = (unsigned)(cy - my - hh) / (unsigned)rh;
                            if (row < SETTINGS_COUNT) {
                                if ((int)row == settings_overlay.expanded) {
                                    settings_overlay.expanded = -1;
                                } else {
                                    settings_overlay.selected = row;
                                    if (settings_entry_choice_count(row) != 0) {
                                        settings_overlay.expanded = (int)row;
                                        int cur = settings_entry_current_choice(&ui_config, row);
                                        settings_overlay.expanded_hover = cur >= 0 ? (unsigned)cur : 0u;
                                    } else {
                                        settings_overlay.expanded = -1;
                                    }
                                }
                            }
                        } else {
                            settings_overlay.expanded = -1;
                        }
                    } else if (cx >= mx && cx < mx + mw && cy >= my + hh && cy < my + th) {
                        unsigned row = (unsigned)(cy - my - hh) / (unsigned)rh;
                        if (row < SETTINGS_COUNT) {
                            settings_overlay.selected = row;
                            unsigned cc2 = settings_entry_choice_count(row);
                            if (cc2 != 0) {
                                settings_overlay.expanded = (int)row;
                                int cur = settings_entry_current_choice(&ui_config, row);
                                settings_overlay.expanded_hover = cur >= 0 ? (unsigned)cur : 0u;
                            } else {
                                /* stepper hit zones mirror the row rendering:
                                   '+' at the right edge, '−' one cell left of
                                   it; anywhere else on the row cycles forward
                                   as before */
                                int cell_w2 = term_renderer_cell_width(renderer);
                                int plus_x = mx + mw - 12 - cell_w2;
                                int minus_x = plus_x - 2 * cell_w2 - 32;
                                /* clicking on or left of the minus button's
                                   cell decrements; everything else (plus
                                   button, row body) cycles forward —
                                   matching the drawn fixed anchors */
                                bool forward = cx > minus_x + cell_w2 + 4;
                                if (settings_cycle_entry(&ui_config, row, forward)) {
                                    apply_font_size(window, &presenter, &renderer, &ui_config, sessions, tabs,
                                                    &content_columns, &content_rows, ui_config.font_size);
                                    g_pad_x = ui_config.window_padding_x;
                                    g_pad_y = ui_config.window_padding_y;
                                }
                            }
                        }
                    } else if (cx < mx || cx >= mx + mw || cy < my || cy >= my + th) {
                        settings_overlay.active = false;
                    } else {
                        consumed = true;
                    }
                    if (consumed) {
                        dirty = true;
                        have_event = SDL_PollEvent(&event);
                        continue;
                    }
                }
                if (context_menu.active) {
                    int hit = context_menu_hit(&context_menu, term_renderer_cell_width(renderer),
                                               term_renderer_cell_height(renderer),
                                               term_renderer_pixel_width(renderer), term_renderer_pixel_height(renderer),
                                               event.button.x, event.button.y);
                    context_menu.active = false;
                    dirty = true;
                    if (event.button.button == SDL_BUTTON_LEFT && hit >= 0 &&
                        HAMBURGER_ITEMS[hit].label != NULL) {
                        UiAction menu_action = HAMBURGER_ITEMS[hit].action;
                        bool repeatable = menu_action == UI_ACTION_FONT_ZOOM_IN ||
                                          menu_action == UI_ACTION_FONT_ZOOM_OUT ||
                                          menu_action == UI_ACTION_FONT_ZOOM_RESET;
                        if (repeatable) context_menu.active = true;
                        if (menu_action == UI_ACTION_FONT_ZOOM_IN || menu_action == UI_ACTION_FONT_ZOOM_OUT ||
                            menu_action == UI_ACTION_FONT_ZOOM_RESET) {
                            menu_apply_zoom(window, &presenter, &renderer, &ui_config, sessions, tabs,
                                            &content_columns, &content_rows, menu_action);
                            dirty = true;
                        } else if (!context_menu_push_action(&ui_config, menu_action)) {
                            /* no keybinding exists for this action: execute it
                             * directly instead of dropping the menu click */
                            if (menu_action == UI_ACTION_SETTINGS_TOGGLE) {
                                settings_overlay.active = !settings_overlay.active;
                                dirty = true;
                            } else if (menu_action == UI_ACTION_THEME_TOGGLE) {
                                for (unsigned channel = 0; channel < 3; channel++) {
                                    uint8_t swap = ui_config.foreground[channel];
                                    ui_config.foreground[channel] = ui_config.background[channel];
                                    ui_config.background[channel] = swap;
                                }
                                apply_font_size(window, &presenter, &renderer, &ui_config, sessions, tabs,
                                                &content_columns, &content_rows, ui_config.font_size);
                                dirty = true;
                            } else if (menu_action == UI_ACTION_CONTRAST_CYCLE) {
                                unsigned current = ui_config.minimum_contrast_x10;
                                ui_config.minimum_contrast_x10 = current <= 10u ? 45u : current <= 45u ? 70u : 10u;
                                apply_font_size(window, &presenter, &renderer, &ui_config, sessions, tabs,
                                                &content_columns, &content_rows, ui_config.font_size);
                                dirty = true;
                            } else if (menu_action == UI_ACTION_PROFILE_NEXT) {
                                if (ui_config.profile_count > 0) {
                                    g_profile_index = (g_profile_index + 1u) % ui_config.profile_count;
                                    const UiProfile *profile = &ui_config.profiles[g_profile_index];
                                    if (profile->font_size >= 6u) ui_config.font_size = profile->font_size;
                                    if (profile->has_colors) {
                                        memcpy(ui_config.foreground, profile->foreground, sizeof(ui_config.foreground));
                                        memcpy(ui_config.background, profile->background, sizeof(ui_config.background));
                                        memcpy(ui_config.palette, profile->palette, sizeof(ui_config.palette));
                                    }
                                    apply_font_size(window, &presenter, &renderer, &ui_config, sessions, tabs,
                                                    &content_columns, &content_rows, ui_config.font_size);
                                    snprintf(notification, sizeof(notification), "profile: %s", profile->name);
                                    notification_frames = 24;
                                    dirty = true;
                                }
                            } else if (menu_action == UI_ACTION_QUAKE_TOGGLE) {
                                static bool quake_hidden_menu = false;
                                if (quake_hidden_menu) {
                                    (void)SDL_ShowWindow(window);
                                    (void)SDL_RaiseWindow(window);
                                    quake_hidden_menu = false;
                                } else {
                                    (void)SDL_HideWindow(window);
                                    quake_hidden_menu = true;
                                }
                                dirty = true;
                            }
                        }
                    }
                    have_event = SDL_PollEvent(&event);
                    continue;
                }
                if (hamburger_menu.active) {
                    int hit = hamburger_hit(&hamburger_menu, term_renderer_cell_width(renderer),
                                            term_renderer_cell_height(renderer),
                                            term_renderer_pixel_width(renderer), content_rows,
                                            event.button.x, event.button.y,
                                            term_renderer_pixel_height(renderer), &ui_config);
                    hamburger_menu.active = false;
                    dirty = true;
                    if (event.button.button == SDL_BUTTON_LEFT && hit >= 0 &&
                        HAMBURGER_ITEMS[hit].label != NULL) {
                        UiAction menu_action = HAMBURGER_ITEMS[hit].action;
                        bool repeatable = menu_action == UI_ACTION_FONT_ZOOM_IN ||
                                          menu_action == UI_ACTION_FONT_ZOOM_OUT ||
                                          menu_action == UI_ACTION_FONT_ZOOM_RESET;
                        if (repeatable) hamburger_menu.active = true;
                        if (menu_action == UI_ACTION_FONT_ZOOM_IN || menu_action == UI_ACTION_FONT_ZOOM_OUT ||
                            menu_action == UI_ACTION_FONT_ZOOM_RESET) {
                            menu_apply_zoom(window, &presenter, &renderer, &ui_config, sessions, tabs,
                                            &content_columns, &content_rows, menu_action);
                            dirty = true;
                        } else if (!context_menu_push_action(&ui_config, menu_action)) {
                            /* no keybinding exists for this action: execute it
                             * directly instead of dropping the menu click */
                            if (menu_action == UI_ACTION_SETTINGS_TOGGLE) {
                                settings_overlay.active = !settings_overlay.active;
                                dirty = true;
                            } else if (menu_action == UI_ACTION_THEME_TOGGLE) {
                                for (unsigned channel = 0; channel < 3; channel++) {
                                    uint8_t swap = ui_config.foreground[channel];
                                    ui_config.foreground[channel] = ui_config.background[channel];
                                    ui_config.background[channel] = swap;
                                }
                                apply_font_size(window, &presenter, &renderer, &ui_config, sessions, tabs,
                                                &content_columns, &content_rows, ui_config.font_size);
                                dirty = true;
                            } else if (menu_action == UI_ACTION_CONTRAST_CYCLE) {
                                unsigned current = ui_config.minimum_contrast_x10;
                                ui_config.minimum_contrast_x10 = current <= 10u ? 45u : current <= 45u ? 70u : 10u;
                                apply_font_size(window, &presenter, &renderer, &ui_config, sessions, tabs,
                                                &content_columns, &content_rows, ui_config.font_size);
                                dirty = true;
                            } else if (menu_action == UI_ACTION_PROFILE_NEXT) {
                                if (ui_config.profile_count > 0) {
                                    g_profile_index = (g_profile_index + 1u) % ui_config.profile_count;
                                    const UiProfile *profile = &ui_config.profiles[g_profile_index];
                                    if (profile->font_size >= 6u) ui_config.font_size = profile->font_size;
                                    if (profile->has_colors) {
                                        memcpy(ui_config.foreground, profile->foreground, sizeof(ui_config.foreground));
                                        memcpy(ui_config.background, profile->background, sizeof(ui_config.background));
                                        memcpy(ui_config.palette, profile->palette, sizeof(ui_config.palette));
                                    }
                                    apply_font_size(window, &presenter, &renderer, &ui_config, sessions, tabs,
                                                    &content_columns, &content_rows, ui_config.font_size);
                                    snprintf(notification, sizeof(notification), "profile: %s", profile->name);
                                    notification_frames = 24;
                                    dirty = true;
                                }
                            } else if (menu_action == UI_ACTION_QUAKE_TOGGLE) {
                                static bool quake_hidden_menu = false;
                                if (quake_hidden_menu) {
                                    (void)SDL_ShowWindow(window);
                                    (void)SDL_RaiseWindow(window);
                                    quake_hidden_menu = false;
                                } else {
                                    (void)SDL_HideWindow(window);
                                    quake_hidden_menu = true;
                                }
                                dirty = true;
                            }
                        }
                    }
                    have_event = SDL_PollEvent(&event);
                    continue;
                }
                if (event.button.button == SDL_BUTTON_RIGHT && (mode == 0 || shift_override)) {
                    context_menu.active = true;
                    context_menu.x = event.button.x;
                    context_menu.y = event.button.y;
                    context_menu.hover = -1;
                    context_menu.scroll = 0;
                    dirty = true;
                    have_event = SDL_PollEvent(&event);
                    continue;
                }
                bool ctrl_click = (SDL_GetModState() & SDL_KMOD_CTRL) != 0;
                int mouse_cell_w = term_renderer_cell_width(renderer);
                int mouse_cell_h = term_renderer_cell_height(renderer);
                float mouse_x = event.button.x;
                float mouse_y = event.button.y;
                bool focus_click = false;
                if ((event.button.button == SDL_BUTTON_LEFT || event.button.button == SDL_BUTTON_MIDDLE) &&
                    mouse_x >= 0.0f && mouse_y >= 0.0f && mouse_y < (float)g_strip_height_px) {
                    unsigned bar_column = (unsigned)(mouse_x / (float)mouse_cell_w);
                    unsigned total_cells = (unsigned)(term_renderer_pixel_width(renderer) / mouse_cell_w);
                    if (event.button.button == SDL_BUTTON_LEFT) {
                        int strip_w3 = term_renderer_pixel_width(renderer);
                        int min_x = winbtn_x(strip_w3, mouse_cell_w, WINBTN_MIN);
                        if ((int)mouse_x >= min_x) {
                            int bw = (int)WINBTN_CELLS * mouse_cell_w;
                            unsigned which = (unsigned)((int)(mouse_x - (float)min_x) / bw);
                            if (which < WINBTN_COUNT) {
                                unsigned actual = WINBTN_MIN + which;
                                if (actual == WINBTN_MIN) {
                                    SDL_MinimizeWindow(window);
                                } else if (actual == WINBTN_MAX) {
                                    if ((SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED) != 0) SDL_RestoreWindow(window);
                                    else SDL_MaximizeWindow(window);
                                } else {
                                    SDL_Event quit_event;
                                    SDL_zero(quit_event);
                                    quit_event.type = SDL_EVENT_QUIT;
                                    SDL_PushEvent(&quit_event);
                                }
                                dirty = true;
                                have_event = SDL_PollEvent(&event);
                                continue;
                            }
                        }
                    }
                    if (event.button.button == SDL_BUTTON_LEFT &&
                        bar_column + HAMBURGER_BUTTON_CELLS + WINBTN_CELLS * WINBTN_COUNT >= total_cells) {
                        hamburger_menu.active = true;
                        hamburger_menu.hover = -1;
                        hamburger_menu.scroll = 0;
                        dirty = true;
                        have_event = SDL_PollEvent(&event);
                        continue;
                    }
                    if (event.button.button == SDL_BUTTON_LEFT &&
                        bar_column >= g_plus_button_cell &&
                        bar_column < g_plus_button_cell + PLUS_BUTTON_CELLS) {
                        if (!context_menu_push_action(&ui_config, UI_ACTION_NEW_TAB)) {
                            pending_new_tab = true;
                        }
                        dirty = true;
                        have_event = SDL_PollEvent(&event);
                        continue;
                    }
                    int raw_hit = tab_bar_hit(sessions, tabs, bar_column);
                    bool close_button_hit = raw_hit >= (int)PTY_HUB_MAX_SESSIONS;
                    int hit_pane = close_button_hit ? raw_hit - (int)PTY_HUB_MAX_SESSIONS : raw_hit;
                    if (hit_pane >= 0 && close_button_hit && event.button.button == SDL_BUTTON_LEFT) {
                        close_armed_pane = hit_pane;
                        close_armed_button = SDL_BUTTON_LEFT;
                        dirty = true;
                        focus_click = true;
                        goto skip_tab_switch;
                    }
                    if (hit_pane >= 0 && event.button.button == SDL_BUTTON_MIDDLE) {
                        close_armed_pane = hit_pane;
                        close_armed_button = SDL_BUTTON_MIDDLE;
                        dirty = true;
                    } else if (hit_pane >= 0 && (unsigned)hit_pane != active_index) {
                        pending_switch = hit_pane;
                        dirty = true;
                    }
                    if (hit_pane >= 0 && event.button.button == SDL_BUTTON_LEFT) {
                        tab_drag_pane = hit_pane;
                        tab_drag_start_cell = (int)(mouse_x / (float)mouse_cell_w);
                        unsigned grab_tab = active_tab_index(sessions, (unsigned)hit_pane);
                        if (g_tab_logical_valid && grab_tab < PTY_HUB_MAX_SESSIONS) {
                            float tab_left = g_tab_anim_valid[grab_tab]
                                ? g_tab_anim_x[grab_tab]
                                : (float)g_tab_logical_x[grab_tab];
                            tab_drag_grab_dx = mouse_x - tab_left;
                        } else {
                            tab_drag_grab_dx = 0.0f;
                        }
                        /* capture keeps motion events flowing (in window-local
                           coordinates, even negative or beyond the frame) when
                           the drag leaves the window — required both for the
                           floating pill and for dock hit-testing */
                        (void)SDL_CaptureMouse(true);
                    }
                    focus_click = true;
                skip_tab_switch:;
                }
                if (event.button.button == SDL_BUTTON_LEFT && mouse_y >= (float)g_strip_height_px) {
                    unsigned clicked_tab = active_tab_index(sessions, active_index);
                    uint16_t cell_column = mouse_cell_coordinate(mouse_x, mouse_cell_w, content_columns);
                    uint16_t cell_row = mouse_cell_coordinate(mouse_y - (float)g_strip_height_px,
                                                              mouse_cell_h, content_rows);
                    SplitLayoutRect hit_rect = {0};
                    int hit_pane = find_tab_pane_at_cell(&tabs[clicked_tab], cell_column, cell_row,
                                                         content_columns, content_rows, &hit_rect);
                    if (hit_pane >= 0 && (unsigned)hit_pane != active_index) {
                        pending_switch = hit_pane;
                        focus_click = true;
                        dirty = true;
                    }
                    /* NOTE: do not pre-subtract the pane offset here. All
                     * downstream consumers (selection, scrollbar, divider,
                     * hyperlink) compute pane-relative coordinates by
                     * subtracting active_pane_mouse_origin(), which already
                     * includes the tab strip height and pane origin. Mutating
                     * mouse_x/mouse_y here double-subtracted the strip height,
                     * shifting press coordinates one row up vs release
                     * coordinates — a single click then spanned a full row. */
                }
                if (!focus_click && event.button.button == SDL_BUTTON_LEFT) {
                    int pane_height = 0;
                    int pane_origin_y = 0;
                    if (scrollbar_hit(sessions, tabs, active_index, content_columns, content_rows,
                                      mouse_cell_w, mouse_cell_h, mouse_x, mouse_y, &pane_height, &pane_origin_y)) {
                        scrollbar_dragging = true;
                        focus_click = true;
                        dirty = true;
                    }
                }
                if (!focus_click && event.button.button == SDL_BUTTON_LEFT &&
                    mouse_y >= (float)g_strip_height_px) {
                    unsigned drag_tab = active_tab_index(sessions, active_index);
                    float padded_x = mouse_x - (float)g_pad_x;
                    float padded_y = mouse_y - (float)g_pad_y - (float)g_strip_height_px;
                    if (padded_x < 0.0f || padded_y < 0.0f) {
                        /* click in the window padding: not a divider drag.
                           do not convert the negative offsets to unsigned. */
                        focus_click = true;
                    } else {
                        uint16_t hit_column = mouse_cell_coordinate(padded_x, mouse_cell_w, content_columns);
                        uint16_t hit_row = mouse_cell_coordinate(padded_y, mouse_cell_h, content_rows);
                        if (hit_column < content_columns && hit_row < content_rows) {
                            int divider = split_layout_divider_hit(&tabs[drag_tab].layout, content_columns, content_rows, hit_column, hit_row);
                            if (divider >= 0) {
                                divider_drag_node = divider;
                                focus_click = true;
                                dirty = true;
                            }
                        }
                    }
                }
                float down_pane_ox = 0.0f;
                float down_pane_oy = 0.0f;
                active_pane_mouse_origin(renderer, sessions, tabs, active_index, content_columns, content_rows,
                                         &down_pane_ox, &down_pane_oy);
                float content_mouse_x = mouse_x - down_pane_ox;
                float content_mouse_y = mouse_y - down_pane_oy;
                if (!focus_click && event.button.button == SDL_BUTTON_LEFT && ctrl_click) {
                    uint16_t column = mouse_cell_coordinate(content_mouse_x, term_renderer_cell_width(renderer), term_columns(terminal));
                    uint16_t row = mouse_cell_coordinate(content_mouse_y, term_renderer_cell_height(renderer), term_rows(terminal));
                    const TermCell *cell = term_view_cell_at(terminal, row, column, scroll_offset);
                    const char *uri = term_cell_hyperlink(terminal, cell);
                    if (uri != NULL) {
                        size_t length = strlen(uri);
                        if (length >= sizeof(hyperlink_prompt.uri)) length = sizeof(hyperlink_prompt.uri) - 1u;
                        memcpy(hyperlink_prompt.uri, uri, length);
                        hyperlink_prompt.uri[length] = '\0';
                        hyperlink_prompt.active = true;
                        dirty = true;
                    }
                } else if (!focus_click && event.button.button == SDL_BUTTON_LEFT && (mode == 0 || shift_override)) {
                    if (getenv("NIATEMU_DEBUG_CLICKS") != NULL)
                        fprintf(stderr, "clk down n=%u x=%.1f y=%.1f cx=%.1f cy=%.1f focus_click=%d\n",
                                (unsigned)event.button.clicks, (double)event.button.x, (double)event.button.y,
                                (double)content_mouse_x, (double)content_mouse_y, focus_click ? 1 : 0);
                    selection.active = true;
                    selection.dragging = true;
                    selection.rectangular = (SDL_GetModState() & SDL_KMOD_ALT) != 0;
                    selection.anchor_column = mouse_cell_coordinate(content_mouse_x, term_renderer_cell_width(renderer), term_columns(terminal));
                    uint16_t view_row = mouse_cell_coordinate(content_mouse_y, term_renderer_cell_height(renderer), term_rows(terminal));
                    selection.anchor_row = logical_row_for_view(terminal, scroll_offset, view_row);
                    selection.current_column = selection.anchor_column;
                    selection.current_row = selection.anchor_row;
                    if (event.button.clicks == 2 && !selection.rectangular) {
                        select_word_at(&sessions[active_index], &selection, selection.anchor_row, selection.anchor_column);
                        selection_finish(&selection, terminal, scroll_offset, ui_config.copy_on_select);
                    } else if (event.button.clicks >= 3 && !selection.rectangular) {
                        uint32_t line_start = selection.anchor_row;
                        uint32_t line_end = selection.anchor_row;
                        uint32_t total_rows = term_scrollback_count(terminal) + term_rows(terminal);
                        while (line_start != 0 && term_logical_row_wrapped(terminal, line_start - 1u)) line_start--;
                        while (line_end + 1u < total_rows && term_logical_row_wrapped(terminal, line_end)) line_end++;
                        selection.dragging = false;
                        selection.anchor_row = line_start;
                        selection.anchor_column = 0;
                        selection.current_row = line_end;
                        selection.current_column = (uint16_t)(term_columns(terminal) - 1u);
                        selection_finish(&selection, terminal, scroll_offset, ui_config.copy_on_select);
                    }
                    dirty = true;
                } else if (!focus_click && event.button.button == SDL_BUTTON_MIDDLE && (mode == 0 || shift_override)) {
                    paste_primary_selection(terminal, &pty, &paste_prompt, ui_config.paste_multiline_mode);
                } else if (!focus_click && mode != 0) {
                    unsigned code = mouse_button_code(event.button.button) + mouse_modifier_bits();
                    report_mouse(terminal, &pty, code, content_mouse_x, content_mouse_y,
                                 term_renderer_cell_width(renderer), term_renderer_cell_height(renderer), false);
                }
                mouse_buttons |= 1u << event.button.button;
            } else if (event.type == SDL_EVENT_MOUSE_BUTTON_UP) {
                if (close_armed_pane >= 0 && event.button.button == close_armed_button) {
                    int armed = close_armed_pane;
                    close_armed_pane = -1;
                    close_armed_button = 0;
                    bool still_on_button = false;
                    if (event.button.y >= 0.0f && event.button.y < (float)g_strip_height_px &&
                        event.button.x >= 0.0f) {
                        int up_cell_w = term_renderer_cell_width(renderer);
                        if (up_cell_w > 0) {
                            unsigned up_column = (unsigned)(event.button.x / (float)up_cell_w);
                            int up_raw = tab_bar_hit(sessions, tabs, up_column);
                            still_on_button = up_raw == armed + (int)PTY_HUB_MAX_SESSIONS;
                        }
                    }
                    if (still_on_button) {
                        if ((unsigned)armed == active_index) {
                            pending_close = true;
                        } else {
                            pending_switch = armed;
                            close_after_switch = true;
                        }
                    }
                    dirty = true;
                } else if (event.button.button == close_armed_button || close_armed_pane >= 0) {
                    close_armed_pane = -1;
                    close_armed_button = 0;
                }
                if (tab_drag_pane >= 0) {
                    /* resolve the drop: dock into another window's strip when
                       the pointer rests on one, tear off into a fresh window
                       when released outside any strip, or end as a plain
                       reorder when back inside our own strip */
                    int dropped_pane = tab_drag_pane;
                    if (g_dock_target_valid && dock_target_socket[0] != '\0') {
                        deferred_migration_pane = dropped_pane;
                        snprintf(deferred_migration_socket, sizeof(deferred_migration_socket),
                                 "%s", dock_target_socket);
                    } else if (tab_drag_out) {
                        bool merge_instead_of_detach = false;
                        if (x11_dock == NULL && session_broker_available) {
                            /* Wayland never exposes other window positions, so
                               x11 dock hit-testing stays disabled. A drag-out
                               from a single-tab window with another niatemu
                               window open is the reverse of tab detach: merge
                               the sole tab back into the other window instead
                               of spawning yet another window and closing this
                               one. Multi-tab windows still tear off normally;
                               explicit move actions are in the hamburger menu. */
                            unsigned active_tabs = 0;
                            for (unsigned scan = 0; scan < PTY_HUB_MAX_SESSIONS; scan++) {
                                if (tabs[scan].active) active_tabs++;
                            }
                            if (active_tabs == 1u &&
                                merge_picker_enumerate(&g_merge_picker, &session_broker,
                                                       control_server.socket_path) > 0) {
                                merge_instead_of_detach =
                                    context_menu_push_action(&ui_config, UI_ACTION_TAB_MERGE);
                            }
                        }
                        if (!merge_instead_of_detach &&
                            !context_menu_push_action(&ui_config, UI_ACTION_TAB_DETACH)) {
                            fprintf(stderr, "no keybinding for tab detach; drag-out ignored\n");
                        }
                    }
                    dirty = true;
                }
                tab_drag_pane = -1;
                tab_drag_start_cell = -1;
                tab_drag_out = false;
                g_dock_target_valid = false;
                dock_target_socket[0] = '\0';
                if (dock_marked_xid != 0) {
                    x11_dock_mark_target(x11_dock, dock_marked_xid, false);
                    dock_marked_xid = 0;
                }
                if (g_tab_drag_active_pane >= 0) {
                    /* let the dropped tab glide from the pill's release point
                       into its logical slot instead of teleporting */
                    unsigned dropped_tab = active_tab_index(sessions, (unsigned)g_tab_drag_active_pane);
                    if (dropped_tab < PTY_HUB_MAX_SESSIONS) {
                        g_tab_anim_x[dropped_tab] = g_tab_drag_pill_x;
                        g_tab_anim_valid[dropped_tab] = true;
                    }
                }
                g_tab_drag_active_pane = -1;
                (void)SDL_CaptureMouse(false);
                if (divider_drag_node >= 0) {
                    divider_drag_node = -1;
                    dirty = true;
                }
                scrollbar_dragging = false;
                unsigned mode = mouse_reporting_modes(terminal);
                bool shift_override = (SDL_GetModState() & SDL_KMOD_SHIFT) != 0;
                float pane_ox = 0.0f;
                float pane_oy = 0.0f;
                active_pane_mouse_origin(renderer, sessions, tabs, active_index, content_columns, content_rows, &pane_ox, &pane_oy);
                float mouse_up_x = event.button.x - pane_ox;
                float mouse_up_y = event.button.y - pane_oy;
                if (event.button.button == SDL_BUTTON_LEFT && selection.dragging) {
                    if (getenv("NIATEMU_DEBUG_CLICKS") != NULL)
                        fprintf(stderr, "clk up x=%.1f y=%.1f dragging\n", (double)mouse_up_x, (double)mouse_up_y);
                    selection.current_column = mouse_cell_coordinate(mouse_up_x, term_renderer_cell_width(renderer), term_columns(terminal));
                    uint16_t view_row = mouse_cell_coordinate(mouse_up_y, term_renderer_cell_height(renderer), term_rows(terminal));
                    selection.current_row = logical_row_for_view(terminal, scroll_offset, view_row);
                    selection.dragging = false;
                    selection_finish(&selection, terminal, scroll_offset, ui_config.copy_on_select);
                    dirty = true;
                } else if (mode != 0 && !shift_override && (mode & TERM_MODE_MOUSE_X10) == 0) {
                    unsigned code = mouse_button_code(event.button.button) + mouse_modifier_bits();
                    report_mouse(terminal, &pty, code, mouse_up_x, mouse_up_y,
                                 term_renderer_cell_width(renderer), term_renderer_cell_height(renderer), true);
                }
                mouse_buttons &= ~(1u << event.button.button);
            } else if (event.type == SDL_EVENT_MOUSE_MOTION) {
                int pointer_pixel_w = term_renderer_pixel_width(renderer);
                bool strip_pointer = event.motion.x >= 0.0f && event.motion.y >= 0.0f &&
                                     event.motion.x < (float)pointer_pixel_w &&
                                     event.motion.y < (float)g_strip_height_px;
                {
                    int hover_cell_w = term_renderer_cell_width(renderer);
                    int new_hover = -1;
                    if (strip_pointer) {
                        unsigned bar_column = (unsigned)(event.motion.x / (float)hover_cell_w);
                        int raw = tab_bar_hit(sessions, tabs, bar_column);
                        new_hover = raw >= 0 ? raw % (int)PTY_HUB_MAX_SESSIONS : -1;
                        if (new_hover >= 0) {
                            int tab_of = sessions[new_hover].tab_index;
                            new_hover = tab_of >= 0 ? tab_of : -1;
                        }
                    }
                    if (new_hover != g_tab_hover) {
                        g_tab_hover = new_hover;
                        dirty = true;
                    }
                }
                {
                    int hover_w = -1;
                    if (strip_pointer) {
                        int strip_w4 = pointer_pixel_w;
                        int cw4 = term_renderer_cell_width(renderer);
                        int min_x4 = winbtn_x(strip_w4, cw4, WINBTN_MIN);
                        if ((int)event.motion.x >= min_x4) {
                            int bw4 = (int)WINBTN_CELLS * cw4;
                            int which4 = (int)(event.motion.x - (float)min_x4) / bw4;
                            if (which4 >= 0 && which4 < (int)WINBTN_COUNT) hover_w = which4;
                        }
                    }
                    if (hover_w != g_winbtn_hover) {
                        g_winbtn_hover = hover_w;
                        dirty = true;
                    }
                }
                if (hamburger_menu.active) {
                    int new_menu_hover = hamburger_hit(&hamburger_menu, term_renderer_cell_width(renderer),
                                                       term_renderer_cell_height(renderer),
                                                       term_renderer_pixel_width(renderer), content_rows,
                                                       event.motion.x, event.motion.y,
                                                       term_renderer_pixel_height(renderer), &ui_config);
                    /* overlay frames invalidate the whole grid: only ask
                       for one when the hit actually changed, not on every
                       pointer motion event across an open menu */
                    if (new_menu_hover != hamburger_menu.hover) {
                        hamburger_menu.hover = new_menu_hover;
                        dirty = true;
                    }
                }
                if (settings_overlay.active) {
                    /* hover feedback: the row under the cursor is selected
                     * before any click, and inside an open choice list the
                     * item under the cursor is highlighted — otherwise there
                     * is no way to tell what a click would hit */
                    int mw = 420;
                    int rh = 26;
                    int hh = 40;
                    int th = hh + (int)SETTINGS_COUNT * rh + 10;
                    if (mw > term_renderer_pixel_width(renderer)) mw = term_renderer_pixel_width(renderer);
                    int mx = (term_renderer_pixel_width(renderer) - mw) / 2;
                    int my = (term_renderer_pixel_height(renderer) - th) / 2;
                    if (mx < 0) mx = 0;
                    if (my < 0) my = 0;
                    int cx = (int)event.motion.x;
                    int cy = (int)event.motion.y;
                    bool in_popup = false;
                    if (settings_overlay.expanded >= 0 &&
                        settings_entry_choice_count((unsigned)settings_overlay.expanded) != 0) {
                        unsigned cc = settings_entry_choice_count((unsigned)settings_overlay.expanded);
                        int lrh = 24;
                        int lx = 0;
                        int ly = 0;
                        int lw = 0;
                        int lh = 0;
                        settings_popup_geometry(term_renderer_pixel_width(renderer), term_renderer_pixel_height(renderer),
                                                mx, my, mw, hh, rh, th,
                                                settings_overlay.expanded, cc, &lx, &ly, &lw, &lh);
                        if (cx >= lx && cx < lx + lw && cy >= ly && cy < ly + lh) {
                            unsigned item = (unsigned)(cy - ly - 4) / (unsigned)lrh;
                            if (item < cc && item != settings_overlay.expanded_hover) {
                                settings_overlay.expanded_hover = item;
                                dirty = true;
                            }
                            in_popup = true;
                        }
                    }
                    if (!in_popup && cx >= mx && cx < mx + mw && cy >= my + hh && cy < my + th) {
                        unsigned row = (unsigned)(cy - my - hh) / (unsigned)rh;
                        if (row < SETTINGS_COUNT && row != settings_overlay.selected) {
                            settings_overlay.selected = row;
                            dirty = true;
                        }
                    }
                }
                if (context_menu.active) {
                    int new_context_hover = context_menu_hit(&context_menu, term_renderer_cell_width(renderer),
                                                             term_renderer_cell_height(renderer),
                                                             term_renderer_pixel_width(renderer), term_renderer_pixel_height(renderer),
                                                             event.motion.x, event.motion.y);
                    if (new_context_hover != context_menu.hover) {
                        context_menu.hover = new_context_hover;
                        dirty = true;
                    }
                }
                if (scrollbar_dragging) {
                    SplitLayoutRect active_rect = {0};
                    if (active_pane_rect(tabs, sessions, active_index, content_columns, content_rows, &active_rect)) {
                        int cell_height_motion = term_renderer_cell_height(renderer);
                        int pane_height = (int)active_rect.rows * cell_height_motion;
                        int pane_origin_y = (int)active_rect.row * cell_height_motion;
                        uint32_t scrollback = term_scrollback_count(terminal);
                        if (scrollback != 0 && pane_height > 0) {
                            double fraction = ((double)event.motion.y - (double)pane_origin_y) / (double)pane_height;
                            if (fraction < 0.0) fraction = 0.0;
                            if (fraction > 1.0) fraction = 1.0;
                            uint16_t new_offset = (uint16_t)((1.0 - fraction) * (double)scrollback);
                            if (new_offset != scroll_offset) {
                                scroll_offset = new_offset;
                                dirty = true;
                            }
                        }
                    }
                }
                if (tab_drag_pane >= 0 && tab_drag_start_cell >= 0) {
                    g_tab_drag_mouse_y = event.motion.y;
                    g_tab_drag_pill_x = event.motion.x - tab_drag_grab_dx;
                    g_tab_drag_active_pane = tab_drag_pane;
                    /* The floating pill follows every pointer update; without
                       marking the frame dirty here the strip only repainted
                       on hover/reorder changes, so dragging across another
                       tab stepped and froze between those events. */
                    dirty = true;
                    /* the drop target is resolved at button release, not mid-drag:
                       dragging back into the strip cancels a tear-off exactly like
                       chrome. while outside the strip, hit-test the pointer (in
                       root coordinates, via mouse capture) against other niatemu
                       windows' published strip rectangles for docking */
                    float strip_h = (float)g_strip_height_px;
                    int pixel_width_value = term_renderer_pixel_width(renderer);
                    float width_f = (float)pixel_width_value;
                    bool out_now = event.motion.y > strip_h * 2.2f || event.motion.y < -8.0f ||
                                   event.motion.x < -8.0f || event.motion.x > width_f + 8.0f;
                    tab_drag_out = out_now;
                    bool was_dock_valid = g_dock_target_valid;
                    g_dock_target_valid = false;
                    if (out_now && x11_dock != NULL) {
                        int window_x = 0;
                        int window_y = 0;
                        SDL_GetWindowPosition(window, &window_x, &window_y);
                        /* motion coordinates were converted to device pixels at
                           dequeue time; x11 root coordinates are logical, and so
                           is the window position SDL reports */
                        float scale = g_font_scale;
                        int root_x = window_x + (int)(event.motion.x / scale);
                        int root_y = window_y + (int)(event.motion.y / scale);
                        uint32_t hit_xid = 0;
                        if (x11_dock_hit(x11_dock, root_x, root_y, dock_target_socket, &hit_xid)) {
                            g_dock_target_valid = true;
                            dock_target_xid = hit_xid;
                        } else {
                            dock_target_socket[0] = '\0';
                        }
                        if (getenv("NIATEMU_DEBUG_DRAG") != NULL) {
                            fprintf(stderr, "dock root=(%d,%d) winpos=(%d,%d) scale=%.2f hit=%d sock=%s\n",
                                    root_x, root_y, window_x, window_y, (double)scale,
                                    (int)g_dock_target_valid, dock_target_socket);
                        }
                    }
                    /* keep the target's strip highlight refreshed while hovering
                       it; clear the previous target as soon as the pointer leaves
                       so windows never stay lit after the drag moves on */
                    if (g_dock_target_valid && dock_target_xid != 0) {
                        if (dock_marked_xid != 0 && dock_marked_xid != dock_target_xid) {
                            x11_dock_mark_target(x11_dock, dock_marked_xid, false);
                        }
                        x11_dock_mark_target(x11_dock, dock_target_xid, true);
                        dock_marked_xid = dock_target_xid;
                    } else if (dock_marked_xid != 0) {
                        x11_dock_mark_target(x11_dock, dock_marked_xid, false);
                        dock_marked_xid = 0;
                    }
                    if (g_dock_target_valid != was_dock_valid || out_now) dirty = true;
                    /* reorder by target ordinal: count how many non-dragged
                       tabs have their center left of the pointer — that is
                       the slot the dragged tab should occupy. the previous
                       incremental cell-step math assumed uniform 6-cell tabs
                       and broke down completely on variable-width titles,
                       moving the wrong number of positions (or tabs other
                       than the dragged one) and scrambling the strip */
                    /* reordering is a strip-local gesture: once the drag
                       leaves the strip band for a tear-off (or the pointer
                       exits the window horizontally), the tab order must
                       freeze exactly where it is — chrome behaves the same.
                       evaluating positions against centers while dragging
                       straight down scrambled the order for no benefit */
                    if (g_tab_logical_valid && !out_now) {
                        unsigned dragged_tab = active_tab_index(sessions, (unsigned)tab_drag_pane);
                        float dragged_w = (float)g_tab_logical_w[dragged_tab];
                        /* the dragged tab follows the pointer preserving the
                           grab offset, so its center is displaced from the
                           pointer by (width/2 - grab_dx) */
                        float dragged_center = event.motion.x - tab_drag_grab_dx + dragged_w / 2.0f;
                        int cur_pos = 0;
                        int des_pos = 0;
                        bool before_dragged = true;
                        for (unsigned ti = 0; ti < PTY_HUB_MAX_SESSIONS; ti++) {
                            if (!tabs[ti].active) continue;
                            if (ti == dragged_tab) { before_dragged = false; continue; }
                            if (before_dragged) cur_pos++;
                            float center = (float)g_tab_logical_x[ti] + (float)g_tab_logical_w[ti] / 2.0f;
                            if (dragged_center > center) des_pos++;
                        }
                        /* cur_pos counts non-dragged tabs before the dragged
                           one: its insertion position among the others */
                        int delta = des_pos - cur_pos;
                        if (getenv("NIATEMU_DEBUG_DRAG") != NULL) {
                            fprintf(stderr, "drag x=%.0f cur=%d des=%d delta=%d dragged_tab=%u\n",
                                    (double)event.motion.x, cur_pos, des_pos, delta, dragged_tab);
                        }
                        if (delta != 0) {
                            move_tab_steps(tabs, sessions, (unsigned)tab_drag_pane, delta);
                            dirty = true;
                        }
                    }
                }
                if (divider_drag_node >= 0) {
                    unsigned drag_tab = active_tab_index(sessions, active_index);
                    uint16_t node_column = 0;
                    uint16_t node_row = 0;
                    uint16_t node_columns = 0;
                    uint16_t node_rows = 0;
                    int mouse_cell_w2 = term_renderer_cell_width(renderer);
                    int mouse_cell_h2 = term_renderer_cell_height(renderer);
                    if (split_layout_node_region(&tabs[drag_tab].layout, divider_drag_node, content_columns, content_rows,
                                                 &node_column, &node_row, &node_columns, &node_rows)) {
                        bool vertical = tabs[drag_tab].layout.nodes[divider_drag_node].vertical;
                        uint8_t ratio = tabs[drag_tab].layout.nodes[divider_drag_node].ratio;
                        if (vertical && node_columns > 1u) {
                            float cell = (event.motion.x - (float)g_pad_x) / (float)mouse_cell_w2 - (float)node_column;
                            int value = (int)((cell * 100.0f) / (float)(node_columns - 1u) + 0.5f);
                            if (value < 10) value = 10;
                            if (value > 90) value = 90;
                            ratio = (uint8_t)value;
                        } else if (!vertical && node_rows > 1u) {
                            float cell = (event.motion.y - (float)g_pad_y) / (float)mouse_cell_h2 - (float)node_row;
                            int value = (int)((cell * 100.0f) / (float)(node_rows - 1u) + 0.5f);
                            if (value < 10) value = 10;
                            if (value > 90) value = 90;
                            ratio = (uint8_t)value;
                        }
                        if (split_layout_set_ratio(&tabs[drag_tab].layout, divider_drag_node, ratio)) {
                            sync_tab_layout(tabs, drag_tab, sessions, content_columns, content_rows);
                            dirty = true;
                        }
                    }
                }
                float pane_ox = 0.0f;
                float pane_oy = 0.0f;
                active_pane_mouse_origin(renderer, sessions, tabs, active_index, content_columns, content_rows, &pane_ox, &pane_oy);
                float mouse_motion_x = event.motion.x - pane_ox;
                float mouse_motion_y = event.motion.y - pane_oy;
                if (selection.dragging) {
                    selection.current_column = mouse_cell_coordinate(mouse_motion_x, term_renderer_cell_width(renderer), term_columns(terminal));
                    uint16_t view_row = mouse_cell_coordinate(mouse_motion_y, term_renderer_cell_height(renderer), term_rows(terminal));
                    selection.current_row = logical_row_for_view(terminal, scroll_offset, view_row);
                    dirty = true;
                } else {
                    TermMode modes = term_modes(terminal);
                    bool report = (modes & TERM_MODE_MOUSE_ANY) != 0 ||
                                  ((modes & TERM_MODE_MOUSE_DRAG) != 0 && mouse_buttons != 0);
                    if (report) {
                        unsigned code = 32u + mouse_modifier_bits();
                        report_mouse(terminal, &pty, code, mouse_motion_x, mouse_motion_y,
                                     term_renderer_cell_width(renderer), term_renderer_cell_height(renderer), false);
                    }
                }
            } else if (event.type == SDL_EVENT_MOUSE_WHEEL) {
                int ticks = event.wheel.integer_y != 0 ? event.wheel.integer_y : (int)event.wheel.y;
                if ((SDL_GetModState() & SDL_KMOD_CTRL) != 0 && !hamburger_menu.active && !context_menu.active) {
                    /* ctrl+scroll zooms, as in browsers and other terminals */
                    unsigned zoom_size = ui_config.font_size;
                    if (ticks > 0) zoom_size++;
                    else if (ticks < 0 && zoom_size > 1) zoom_size--;
                    if (zoom_size != ui_config.font_size) {
                        if (!apply_font_size(window, &presenter, &renderer, &ui_config, sessions, tabs,
                                             &content_columns, &content_rows, zoom_size)) {
                            fprintf(stderr, "failed to change terminal font size\n");
                        }
                        dirty = true;
                    }
                    have_event = SDL_PollEvent(&event);
                    continue;
                }
                if (hamburger_menu.active || context_menu.active) {
                    unsigned *scroll = hamburger_menu.active ? &hamburger_menu.scroll : &context_menu.scroll;
                    if (ticks < 0) {
                        unsigned next = *scroll;
                        while (next + 1u < HAMBURGER_COUNT) {
                            next++;
                            if (HAMBURGER_ITEMS[next].label != NULL) break;
                        }
                        if (next != *scroll && HAMBURGER_ITEMS[next].label != NULL) {
                            *scroll = next;
                            dirty = true;
                        }
                    } else if (ticks > 0 && *scroll > 0) {
                        unsigned next = *scroll;
                        while (next > 0) {
                            next--;
                            if (HAMBURGER_ITEMS[next].label != NULL) break;
                        }
                        if (HAMBURGER_ITEMS[next].label != NULL) {
                            *scroll = next;
                            dirty = true;
                        }
                    }
                    have_event = SDL_PollEvent(&event);
                    continue;
                }
                if (mouse_reporting_modes(terminal) != 0) {
                    if (ticks != 0) {
                        unsigned code = ticks > 0 ? 64u : 65u;
                        float pane_ox = 0.0f;
                        float pane_oy = 0.0f;
                        active_pane_mouse_origin(renderer, sessions, tabs, active_index, content_columns, content_rows, &pane_ox, &pane_oy);
                        report_mouse(terminal, &pty, code + mouse_modifier_bits(),
                                     event.wheel.mouse_x - pane_ox, event.wheel.mouse_y - pane_oy,
                                     term_renderer_cell_width(renderer), term_renderer_cell_height(renderer), false);
                    }
                } else if ((term_modes(terminal) & TERM_MODE_ALTERNATE_SCROLL) != 0 &&
                           term_screen(terminal) == TERM_SCREEN_ALTERNATE) {
                    int amount = ticks < 0 ? -ticks : ticks;
                    if (amount > 32) amount = 32;
                    bool application = (term_modes(terminal) & TERM_MODE_APPLICATION_CURSOR) != 0;
                    const char *sequence = ticks > 0
                        ? (application ? "\x1bOA" : "\x1b[A")
                        : (application ? "\x1bOB" : "\x1b[B");
                    for (int i = 0; i < amount; i++) write_bytes(&pty, sequence, 3);
                } else if (term_screen(terminal) == TERM_SCREEN_NORMAL) {
                    if (ticks > 0) {
                        uint16_t maximum = term_scrollback_count(terminal);
                        uint32_t next = (uint32_t)scroll_offset + (uint32_t)ticks * 3u;
                        scroll_offset = next > maximum ? maximum : (uint16_t)next;
                    } else if (ticks < 0) {
                        uint32_t amount = (uint32_t)(-ticks) * 3u;
                        scroll_offset = amount > scroll_offset ? 0 : (uint16_t)(scroll_offset - amount);
                    }
                    dirty = true;
                }
            } else if (event.type == SDL_EVENT_SYSTEM_THEME_CHANGED) {
                bool dark = platform_color_scheme_dark(&ui_config);
                for (unsigned session_index = 0; session_index < PTY_HUB_MAX_SESSIONS; session_index++) {
                    if (!sessions[session_index].active) continue;
                    term_set_color_scheme_dark(sessions[session_index].terminal, dark);
                    forward_terminal_responses(sessions[session_index].terminal, &sessions[session_index].pty);
                }
            } else if (event.type == SDL_EVENT_WINDOW_EXPOSED) {
                /* the X server does not preserve occluded window content:
                   when an overlapping window moves away, the uncovered
                   regions are lost and must be repainted. damage-only
                   presentation makes this fatal without help — unchanged
                   rows are never rewritten, so their pixels are never
                   re-pushed and the window stays black exactly where it was
                   covered. invalidate forces a full repaint + full push */
                term_renderer_invalidate(renderer);
                dirty = true;
            } else if (event.type == SDL_EVENT_WINDOW_FOCUS_GAINED) {
                last_input_x = -1;
                window_focused = true;
                if ((term_modes(terminal) & TERM_MODE_FOCUS_EVENTS) != 0) write_bytes(&pty, "\x1b[I", 3);
            } else if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
                window_focused = false;
                if ((term_modes(terminal) & TERM_MODE_FOCUS_EVENTS) != 0) write_bytes(&pty, "\x1b[O", 3);
            } else if (event.type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED) {
                last_input_x = -1;
                float new_scale = measure_window_scale(window);
                /* scales are quantized to small rational steps by the
                   compositor — an epsilon comparison is the correct
                   equality test for them, not bitwise inequality noise */
                if (fabsf(new_scale - g_font_scale) > 0.001f) {
                    g_font_scale = new_scale;
                    (void)apply_font_size(window, &presenter, &renderer, &ui_config, sessions, tabs,
                                          &content_columns, &content_rows, ui_config.font_size);
                    dirty = true;
                }
            } else if (event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
                int pixel_width = 0;
                int pixel_height = 0;
                if (SDL_GetWindowSizeInPixels(window, &pixel_width, &pixel_height)) {
                    int usable_w = pixel_width - (int)(2u * g_pad_x);
                    int usable_h = pixel_height - (int)(2u * g_pad_y);
                    if (usable_w < 1) usable_w = 1;
                    if (usable_h < 1) usable_h = 1;
                    uint16_t columns = (uint16_t)(usable_w / term_renderer_cell_width(renderer));
                    int cell_h_px2 = term_renderer_cell_height(renderer);
                    int strip_px2 = cell_h_px2 + cell_h_px2 / 2;
                    int content_h2 = usable_h - strip_px2;
                    if (content_h2 < cell_h_px2) content_h2 = cell_h_px2;
                    uint16_t rows = (uint16_t)(content_h2 / cell_h_px2);
                    rows = clamp_rows_to_window(rows, cell_h_px2, pixel_height);
                    if (columns < 4) columns = 4;
                    if (rows < 1) rows = 1;
                    if (columns > MAX_COLUMNS) columns = MAX_COLUMNS;
                    if (rows > MAX_ROWS - 2u) rows = (uint16_t)(MAX_ROWS - 2u);
                    content_columns = columns;
                    content_rows = rows;
                    sync_all_tab_layouts(tabs, sessions, columns, rows);
                    if (term_renderer_resize(renderer, columns, (uint16_t)(rows + 2u))) {
                        selection.active = false;
                        selection.dragging = false;
                        if (!presenter.use_window_surface) {
                            SDL_DestroyTexture(presenter.texture);
                            presenter.texture = presenter_create_texture(&presenter, renderer);
                        }
                        dirty = true;
                    }
                }
            }
            have_event = SDL_PollEvent(&event);
        } while (have_event);

        /* event handlers can release the active session mid-iteration (tab
           close, detach, merge) — re-read rather than trusting the loop-top
           copy, which would point at freed memory */
        terminal = sessions[active_index].terminal;

        for (unsigned session_index = 0; session_index < PTY_HUB_MAX_SESSIONS; session_index++) {
            if (sessions[session_index].active && sessions[session_index].hub_slot >= 0) {
                pty_hub_clear_notification(&pty_hub, (unsigned)sessions[session_index].hub_slot);
                read_hub_stream(&sessions[session_index], &pty_hub);
                uint32_t taken_events = term_take_events(sessions[session_index].terminal);
                if ((taken_events & TERM_EVENT_IMAGE) != 0) {
                    platform_handle_image_event(sessions[session_index].terminal,
                                                term_renderer_cell_width(renderer),
                                                term_renderer_cell_height(renderer));
                    term_image_payload_release(sessions[session_index].terminal);
                    term_renderer_invalidate(renderer);
                    dirty = true;
                }
                /* A placement may already have disappeared while the
                   decoder was running, even if no more frames follow. */
                if (image_count != 0 && platform_image_prune(sessions[session_index].terminal)) {
                    term_renderer_invalidate(renderer);
                    dirty = true;
                }
                if (session_index == active_index) {
                    ui.pending_events |= taken_events;
                } else {
                    sessions[session_index].ui.pending_events |= taken_events;
                    if ((sessions[session_index].ui.pending_events & (TERM_EVENT_BELL | TERM_EVENT_NOTIFICATION)) != 0) {
                        sessions[session_index].ui.attention = true;
                        dirty = true;
                    }
                }
            }
        }
        ui.attention = false;
        uint32_t events = ui.pending_events;
        ui.pending_events = 0;
        uint16_t current_scrollback_count = terminal != NULL ? term_scrollback_count(terminal) : 0;
        uint32_t current_scrollback_epoch = terminal != NULL ? term_scrollback_epoch(terminal) : 0;
        uint32_t pushes = current_scrollback_epoch - previous_scrollback_epoch;
        int32_t count_delta = (int32_t)current_scrollback_count - (int32_t)previous_scrollback_count;
        uint32_t evictions = 0;
        if (pushes != 0 && count_delta >= 0 && (uint32_t)count_delta <= pushes) {
            evictions = pushes - (uint32_t)count_delta;
        }
        if (terminal != NULL) {
            export_scrollback_history(terminal, history_file, pushes, current_scrollback_count);
        }
        if (scroll_offset != 0 && pushes != 0) {
            uint32_t anchored = (uint32_t)scroll_offset + pushes;
            scroll_offset = anchored > current_scrollback_count ? current_scrollback_count : (uint16_t)anchored;
        }
        if (evictions != 0) {
            (void)adjust_selection_for_eviction(&selection, evictions);
            if (vi.row < evictions) vi.row = 0;
            else vi.row -= evictions;
        }
        previous_scrollback_count = current_scrollback_count;
        previous_scrollback_epoch = current_scrollback_epoch;
        if (term_screen(terminal) == TERM_SCREEN_ALTERNATE) {
            scroll_offset = 0;
        } else if (scroll_offset > current_scrollback_count) {
            scroll_offset = current_scrollback_count;
        }
        if ((term_modes(terminal) & TERM_MODE_SCROLL_ON_OUTPUT) != 0 &&
            (events & (TERM_EVENT_SCREEN_CHANGED | TERM_EVENT_SCROLLBACK_CHANGED)) != 0 && scroll_offset != 0) {
            scroll_offset = 0;
            dirty = true;
        }
        if ((events & TERM_EVENT_BELL) != 0) {
            if ((term_modes(terminal) & TERM_MODE_BELL_URGENT) != 0) {
                (void)SDL_FlashWindow(window, SDL_FLASH_UNTIL_FOCUSED);
            }
            if ((term_modes(terminal) & TERM_MODE_BELL_RAISES_WINDOW) != 0) {
                (void)SDL_RaiseWindow(window);
            }
            if (ui_config.bell_mode == UI_BELL_VISUAL) {
                /* ~150ms at the typical 60hz present cadence: 2 frames (~33ms) was
                           below the flicker-fusion threshold for most users and
                           read as "did anything happen?" — the wash+frame needs
                           long enough to actually register */
                        bell_flash_frames = 9;
                dirty = true;
            }
        }
        if ((events & TERM_EVENT_NOTIFICATION) != 0) {
            (void)term_notification_copy_text(terminal, notification, sizeof(notification));
            notification_frames = 12;
            (void)SDL_FlashWindow(window, SDL_FLASH_BRIEFLY);
            /* notification flood protection: a hostile stream must not be able
             * to spam the desktop with unlimited notifications */
            static unsigned notification_count = 0;
            static uint64_t notification_window_start = 0;
            uint64_t now_ms = SDL_GetTicks();
            if (now_ms - notification_window_start > RESOURCE_POLICY_NOTIFICATION_WINDOW_MS) {
                notification_window_start = now_ms;
                notification_count = 0;
            }
            if (!window_focused && notification_count < RESOURCE_POLICY_NOTIFICATION_MAX) {
                notification_count++;
                (void)session_broker_notify(&session_broker, notification);
            }
            dirty = true;
        }
        if ((events & TERM_EVENT_TITLE_CHANGED) != 0) {
            /* fresh shells have no title until the first OSC sequence; an
               empty window title reads as a broken window in taskbars and
               window lists — use the same fallback the tab strip does */
            unsigned wt_tab = active_tab_index(sessions, active_index);
            (void)SDL_SetWindowTitle(window, tab_display_title(tabs, sessions, wt_tab, (int)active_index));
        }
        if ((events & TERM_EVENT_PROGRESS) != 0) {
            dirty = true;
        }
        if ((events & TERM_EVENT_COLOR_CHANGED) != 0) {
            uint8_t palette[256][3];
            uint8_t foreground[3];
            uint8_t background[3];
            uint8_t cursor[3];
            term_copy_palette(terminal, palette);
            term_default_color_rgb(terminal, true, foreground);
            term_default_color_rgb(terminal, false, background);
            term_cursor_color_rgb(terminal, cursor);
            term_renderer_set_color_state(renderer, foreground, background, cursor, (const uint8_t (*)[3])palette);
            unsigned luminance = (unsigned)background[0] * 299u +
                                 (unsigned)background[1] * 587u +
                                 (unsigned)background[2] * 114u;
            term_set_color_scheme_dark(terminal, luminance < 128000u);
            forward_terminal_responses(terminal, &pty);
            dirty = true;
        }
        if ((events & TERM_EVENT_SIZE_CHANGED) != 0 &&
            tabs[active_tab_index(sessions, active_index)].layout.pane_count == 1u) {
            uint16_t columns = term_columns(terminal);
            uint16_t rows = term_rows(terminal);
            uint16_t old_content_rows = content_rows;
            content_columns = columns;
            content_rows = rows;
            if (columns * (uint16_t)term_renderer_cell_width(renderer) != (uint16_t)term_renderer_pixel_width(renderer) ||
                rows * (uint16_t)term_renderer_cell_height(renderer) != (uint16_t)term_renderer_pixel_height(renderer)) {
                if (term_renderer_resize(renderer, columns, (uint16_t)(rows + 1u)) && !presenter.use_window_surface) {
                    SDL_DestroyTexture(presenter.texture);
                    presenter.texture = presenter_create_texture(&presenter, renderer);
                }
            }
            posix_pty_resize(&pty, columns, rows);
            /* when only the column count changed (e.g. DECCOLM 80/132) keep the
               window height exactly as the user has it — snapping it to the
               cell grid would move the window on every mode flip */
            if (rows == old_content_rows) {
                int cur_win_h = 0;
                int cur_win_w = 0;
                SDL_GetWindowSize(window, &cur_win_w, &cur_win_h);
                (void)cur_win_w;
                SDL_SetWindowSize(window, term_renderer_pixel_width(renderer), cur_win_h);
            } else {
                SDL_SetWindowSize(window, term_renderer_pixel_width(renderer), term_renderer_pixel_height(renderer));
            }
            selection.active = false;
            selection.dragging = false;
            dirty = true;
        }
        if ((events & TERM_EVENT_OSC52) != 0 && ui_config.osc52_mode != UI_OSC52_DISABLED) {
            char clipboard_text[2049];
            (void)term_osc52_copy_text(terminal, clipboard_text, sizeof(clipboard_text));
            uint8_t targets = term_osc52_targets(terminal);
            if (ui_config.osc52_mode == UI_OSC52_ENABLED) {
                if ((targets & TERM_OSC52_TARGET_CLIPBOARD) != 0) (void)SDL_SetClipboardText(clipboard_text);
                if ((targets & TERM_OSC52_TARGET_PRIMARY) != 0) (void)SDL_SetPrimarySelectionText(clipboard_text);
            } else {
                /* confirm mode: a remote application (ssh) must not plant
                   clipboard contents unprompted — hold the write until the
                   user approves it */
                Osc52Prompt *prompt = &osc52_prompt;
                free(prompt->text);
                prompt->text = strdup(clipboard_text);
                prompt->targets = targets;
                prompt->active = prompt->text != NULL;
                dirty = true;
            }
        }
        if ((events & (TERM_EVENT_SCREEN_CHANGED | TERM_EVENT_CURSOR_CHANGED | TERM_EVENT_SCROLLBACK_CHANGED)) != 0) {
            dirty = true;
        }
        bool shell_gone = sessions[active_index].hub_slot >= 0 &&
            pty_hub_input_closed(&pty_hub, (unsigned)sessions[active_index].hub_slot);
#ifdef NIATEMU_ISOLATED
        /* the parser is forked by the broker, not the ui — waitpid cannot
           see it, and the hub watches the input channel which outlives the
           shell. parser death (visible as control-channel eof) is the
           shell-death signal in this architecture */
        if (!shell_gone && sessions[active_index].terminal != NULL &&
            !iso_shim_child_alive(sessions[active_index].terminal)) {
            shell_gone = true;
        }
#endif
        if (shell_gone) {
            pending_close = true;
        }
        if (control_server_enabled) {
            control_server_publish_tabs(&control_server, sessions, tabs, active_index);
        }
        if (x11_dock != NULL && control_server_enabled &&
            g_strip_height_px > 0 && g_strip_height_px != dock_published_strip_h) {
            x11_dock_publish(x11_dock, control_server.socket_path, (uint32_t)g_strip_height_px);
            dock_published_strip_h = g_strip_height_px;
        }
        if (x11_dock != NULL) {
            /* another window dragging a tab over our strip sets a property on
               our x window; translate it into a render flag. the highlight
               expires without refreshes because a crashed dragger cannot
               clear its mark — xcb timestamps only need relative comparison
               here, so no clock conversion is required */
            uint32_t mark_ms = 0;
            bool marked = x11_dock_marked(x11_dock, &mark_ms);
            bool highlight = false;
            if (marked) {
                if (mark_ms != dock_last_mark_ms) {
                    dock_last_mark_ms = mark_ms;
                    dock_mark_refresh_ticks = SDL_GetTicks();
                }
                /* generous expiry: the dragger refreshes only on motion, so a
                   pointer resting on the strip must not let the highlight die
                   mid-drag. crash residue lasts a few seconds at most */
                highlight = SDL_GetTicks() - dock_mark_refresh_ticks < 4000u;
            }
            if (highlight != g_strip_drop_highlight) {
                g_strip_drop_highlight = highlight;
                dirty = true;
            }
        }
        if (dirty && term_synchronized_output(terminal)) {
            dirty = false;
        }
        bool frame_due = true;
        if (dirty && last_present_ns != 0) {
            uint64_t due_ns = last_present_ns + frame_interval_ns;
            if (SDL_GetTicksNS() < due_ns) frame_due = false;
        }
        if (dirty && frame_due) {
            uint64_t frame_started_ns = SDL_GetTicksNS();
            TermCellPoint cursor = term_cursor(terminal);
            int cursor_x = (int)cursor.column * term_renderer_cell_width(renderer);
            int cursor_y = ((int)cursor.row + 1) * term_renderer_cell_height(renderer);
            SDL_Rect input_area = {
                .x = 0,
                .y = cursor_y,
                .w = term_renderer_pixel_width(renderer),
                .h = term_renderer_cell_height(renderer),
            };
            if ((cursor_x != last_input_x || !SDL_RectsEqual(&last_input_area, &input_area)) &&
                SDL_SetTextInputArea(window, &input_area, cursor_x)) {
                last_input_area = input_area;
                last_input_x = cursor_x;
            }
            if (!present(&presenter, renderer, sessions, tabs, active_index, content_columns, content_rows,
                         scroll_offset, &selection, &ime, &search, &hyperlink_prompt, &paste_prompt, &osc52_prompt, &url_hints, &vi,
                         notification_frames != 0 ? notification : NULL, bell_flash_frames != 0,
                         &unicode_input, &context_menu, &settings_overlay, &ui_config, &hamburger_menu, &tab_rename)) {
                fprintf(stderr, "failed to present terminal framebuffer: %s\n", SDL_GetError());
                running = false;
            }
            dirty = false;
            /* Charge rendering against the budget. Input priority lasts
               just one presentation, not the rest of a PTY burst. */
            last_present_ns = frame_started_ns;
            frame_interval_ns = FRAME_INTERVAL_NS;
            bool settings_animating = settings_overlay.active &&
                (anim_ease_out(g_settings_opened_ms, UI_ANIM_PANEL_MS) < 1.0f ||
                 (settings_overlay.expanded >= 0 && anim_ease_out(g_popup_opened_ms, UI_ANIM_POPUP_MS) < 1.0f));
            if (settings_animating) {
                dirty = true;
            }
            if (g_tab_anim_in_progress) {
                dirty = true;
            }
            if (bell_flash_frames != 0) {
                bell_flash_frames--;
                dirty = true;
            }
            if (notification_frames != 0) {
                notification_frames--;
                dirty = true;
            }
        }

        sessions[active_index].ui = ui;
        if (pending_new_tab) {
            pending_new_tab = false;
            if (!session_broker_available) {
                fprintf(stderr, "session broker unavailable; cannot create tab\n");
            } else {
                TermConfig tab_config = config;
                tab_config.columns = content_columns;
                tab_config.rows = content_rows;
                char inherited_directory[1024];
                const char *directory = sessions[active_index].fallback_working_directory;
                if (term_working_directory_copy(terminal, inherited_directory, sizeof(inherited_directory)) != 0) {
                    directory = inherited_directory;
                }
                unsigned slot = 0;
                if (create_new_tab_session(sessions, tabs, &tab_config, &ui_config,
                                           &session_broker, &pty_hub, directory, NULL, &slot)) {
                    pending_switch = (int)slot;
                } else {
                    fprintf(stderr, "maximum tab count reached or spawn failed\n");
                }
            }
        }
        if (deferred_migration_pane >= 0) {
            int migration_pane = deferred_migration_pane;
            char migration_socket[X11_DOCK_SOCKET_CAPACITY];
            snprintf(migration_socket, sizeof(migration_socket), "%s", deferred_migration_socket);
            deferred_migration_pane = -1;
            deferred_migration_socket[0] = '\0';
            if (migrate_tab_into_socket(sessions, tabs, migration_pane,
                                        &session_broker, session_broker_available,
                                        &pty_hub, migration_socket)) {
                int replacement = -1;
                for (unsigned tab_index = 0; tab_index < PTY_HUB_MAX_SESSIONS; tab_index++) {
                    if (tabs[tab_index].active) {
                        replacement = tab_active_pane(tabs, sessions, tab_index);
                        if (replacement >= 0) break;
                    }
                }
                if (replacement < 0) {
                    running = false;
                } else {
                    active_index = (unsigned)replacement;
                    sync_session_presentation(&presenter, window, renderer, sessions[active_index].terminal, content_columns, content_rows);
                    dirty = true;
                }
            } else {
                fprintf(stderr, "tab migration to other window failed\n");
            }
            if (getenv("NIATEMU_DEBUG_DRAG") != NULL)
                fprintf(stderr, "migration dispatch done pane=%d\n", migration_pane);
        }
        if (pending_close) {
            unsigned active_count = 0;
            for (unsigned session_index = 0; session_index < PTY_HUB_MAX_SESSIONS; session_index++) {
                if (sessions[session_index].active) active_count++;
            }
            if (active_count == 1u && session_fd >= 0) {
                WorkspaceSnapshot snapshot;
                build_workspace_snapshot(sessions, tabs, active_index, &snapshot);
                snapshot_fill_window_size(window, &snapshot);
                if (!workspace_snapshot_write_fd(session_fd, &snapshot)) {
                    fprintf(stderr, "failed to autosave workspace session\n");
                }
            }
            unsigned closing_tab = active_tab_index(sessions, active_index);
            if (tabs[closing_tab].active && tabs[closing_tab].layout.pane_count <= 1u) {
                closed_tab_history_push(&sessions[active_index], tabs[closing_tab].custom_title);
            }
            terminal_session_close(&sessions[active_index], &pty_hub);
            pending_close = false;
            int replacement = -1;
            if (tabs[closing_tab].active && tabs[closing_tab].layout.pane_count > 1u) {
                int leaf = split_layout_find_leaf(&tabs[closing_tab].layout, (int)active_index);
                if (leaf >= 0) (void)split_layout_close(&tabs[closing_tab].layout, leaf);
                replacement = tab_active_pane(tabs, sessions, closing_tab);
                sync_tab_layout(tabs, closing_tab, sessions, content_columns, content_rows);
            } else {
                tabs[closing_tab].active = false;
                tabs[closing_tab].custom_title[0] = '\0';
                tabs[closing_tab].layout.root = -1;
                tabs[closing_tab].layout.active_node = -1;
                tabs[closing_tab].layout.pane_count = 0;
                if (closing_tab < PTY_HUB_MAX_SESSIONS) g_tab_anim_valid[closing_tab] = false;
                for (unsigned tab_index = 0; tab_index < PTY_HUB_MAX_SESSIONS; tab_index++) {
                    if (tabs[tab_index].active) {
                        replacement = tab_active_pane(tabs, sessions, tab_index);
                        if (replacement >= 0) break;
                    }
                }
            }
            if (replacement < 0) {
                running = false;
            } else {
                active_index = (unsigned)replacement;
                sync_session_presentation(&presenter, window, renderer, sessions[active_index].terminal, content_columns, content_rows);
                dirty = true;
            }
        } else if (pending_switch >= 0 && pending_switch < (int)PTY_HUB_MAX_SESSIONS &&
                   sessions[pending_switch].active) {
            active_index = (unsigned)pending_switch;
            sync_session_presentation(&presenter, window, renderer, sessions[active_index].terminal, content_columns, content_rows);
            dirty = true;
            if (close_after_switch) {
                close_after_switch = false;
                pending_close = true;
            }
        }
        pending_switch = -1;

    }

#undef scroll_offset
#undef previous_scrollback_count
#undef previous_scrollback_epoch
#undef selection
#undef ime
#undef search
#undef vi
#undef ime_key_suppresses_text
#undef bell_flash_frames
#undef notification_frames
#undef notification
#undef hyperlink_prompt
#undef paste_prompt
#undef url_hints

    bool any_active_session = false;
    for (unsigned session_index = 0; session_index < PTY_HUB_MAX_SESSIONS; session_index++) {
        if (sessions[session_index].active) {
            any_active_session = true;
            break;
        }
    }
    if (any_active_session && session_fd >= 0) {
        WorkspaceSnapshot snapshot;
        build_workspace_snapshot(sessions, tabs, active_index, &snapshot);
                snapshot_fill_window_size(window, &snapshot);
        if (!workspace_snapshot_write_fd(session_fd, &snapshot)) {
            fprintf(stderr, "failed to autosave workspace session\n");
        }
    }
    if (blink_timer != 0) (void)SDL_RemoveTimer(blink_timer);
    if (control_server_enabled) control_server_stop(&control_server);
    for (unsigned session_index = 0; session_index < PTY_HUB_MAX_SESSIONS; session_index++) {
        terminal_session_close(&sessions[session_index], &pty_hub);
    }
#ifdef NIATEMU_ISOLATED
    iso_shim_drop_view();
    view_expiry_ms = 0;
#endif
    g_output_hub = NULL;
    pty_hub_stop(&pty_hub);
    presenter_destroy(&presenter);
    SDL_DestroyWindow(window);
    SDL_Quit();
    term_renderer_free(renderer);
    url_broker_stop(&url_broker);
    font_broker_stop(&font_broker);
    session_broker_stop(&session_broker);
    /* reap the image helper: it is this process's child, and leaving its
       teardown to process exit strands a defunct entry for every broker
       stop above that takes real time (and forever if this path is ever
       reused without exiting) */
    image_decoder_stop(&image_decoder);
    g_image_decoder = NULL;
    if (history_file != NULL) fclose(history_file);
    if (session_fd >= 0) close(session_fd);
    if (scrollback_export_fd >= 0) close(scrollback_export_fd);
    return 0;
}
