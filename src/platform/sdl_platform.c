#include "core/term.h"
#include "platform/platform.h"
#include "platform/pty_posix.h"
#include "render/render.h"

#include <SDL3/SDL.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INITIAL_COLUMNS 80u
#define INITIAL_ROWS 24u
#define MAX_COLUMNS 160u
#define MAX_ROWS 80u

static void write_bytes(PosixPty *pty, const void *bytes, size_t length)
{
    if (pty->master >= 0 && length != 0) {
        (void)posix_pty_write(pty, bytes, length);
    }
}

static void write_key(PosixPty *pty, const SDL_KeyboardEvent *key)
{
    if ((key->mod & SDL_KMOD_CTRL) != 0) {
        if (key->key >= SDLK_A && key->key <= SDLK_Z) {
            uint8_t value = (uint8_t)(key->key - SDLK_A + 1u);
            write_bytes(pty, &value, 1);
            return;
        }
        if (key->key == SDLK_LEFTBRACKET) {
            write_bytes(pty, "\x1b", 1);
            return;
        }
    }

    const char *sequence = NULL;
    switch (key->key) {
    case SDLK_RETURN:
    case SDLK_RETURN2: sequence = "\r"; break;
    case SDLK_BACKSPACE: sequence = "\x7f"; break;
    case SDLK_TAB: sequence = "\t"; break;
    case SDLK_ESCAPE: sequence = "\x1b"; break;
    case SDLK_UP: sequence = "\x1b[A"; break;
    case SDLK_DOWN: sequence = "\x1b[B"; break;
    case SDLK_RIGHT: sequence = "\x1b[C"; break;
    case SDLK_LEFT: sequence = "\x1b[D"; break;
    case SDLK_HOME: sequence = "\x1b[H"; break;
    case SDLK_END: sequence = "\x1b[F"; break;
    case SDLK_PAGEUP: sequence = "\x1b[5~"; break;
    case SDLK_PAGEDOWN: sequence = "\x1b[6~"; break;
    case SDLK_DELETE: sequence = "\x1b[3~"; break;
    default: break;
    }
    if (sequence != NULL) {
        write_bytes(pty, sequence, strlen(sequence));
    }
}

static void forward_terminal_responses(TermTerminal *terminal, PosixPty *pty)
{
    uint8_t output[512];
    size_t length;
    while ((length = term_take_output(terminal, output, sizeof(output))) != 0) {
        write_bytes(pty, output, length);
    }
}

static void read_pty(TermTerminal *terminal, PosixPty *pty)
{
    uint8_t input[4096];
    for (unsigned iteration = 0; iteration < 16; iteration++) {
        ssize_t length = posix_pty_read(pty, input, sizeof(input));
        if (length > 0) {
            term_write(terminal, input, (size_t)length);
            forward_terminal_responses(terminal, pty);
            if ((size_t)length < sizeof(input)) {
                break;
            }
            continue;
        }
        break;
    }
}

static SDL_Texture *create_texture(SDL_Renderer *renderer, TermRenderer *term_renderer)
{
    return SDL_CreateTexture(renderer,
                             SDL_PIXELFORMAT_ARGB8888,
                             SDL_TEXTUREACCESS_STREAMING,
                             term_renderer_pixel_width(term_renderer),
                             term_renderer_pixel_height(term_renderer));
}

static void present(SDL_Renderer *sdl_renderer, SDL_Texture *texture, TermRenderer *renderer, TermTerminal *terminal)
{
    if (!term_renderer_draw(renderer, terminal)) {
        return;
    }
    (void)SDL_UpdateTexture(texture,
                            NULL,
                            term_renderer_pixels(renderer),
                            (int)term_renderer_pitch(renderer));
    (void)SDL_RenderClear(sdl_renderer);
    (void)SDL_RenderTexture(sdl_renderer, texture, NULL, NULL);
    (void)SDL_RenderPresent(sdl_renderer);
}

int aegis_platform_run(int argc, char **argv)
{
    (void)argc;
    const char *shell = argc > 1 ? argv[1] : getenv("SHELL");
    if (shell == NULL) {
        shell = "/bin/sh";
    }

    TermConfig config = {
        .columns = INITIAL_COLUMNS,
        .rows = INITIAL_ROWS,
        .max_columns = MAX_COLUMNS,
        .max_rows = MAX_ROWS,
        .scrollback_lines = 1000,
    };
    TermError error = TERM_ERROR_NONE;
    TermTerminal *terminal = term_new(&config, &error);
    if (terminal == NULL) {
        fprintf(stderr, "failed to create terminal core: %d\n", (int)error);
        return 1;
    }

    TermRenderer *renderer = term_renderer_new(INITIAL_COLUMNS, INITIAL_ROWS);
    if (renderer == NULL) {
        fprintf(stderr, "failed to create renderer\n");
        term_free(terminal);
        return 1;
    }

    PosixPty pty = {.master = -1, .child = -1};
    if (!posix_pty_spawn(&pty, shell, INITIAL_COLUMNS, INITIAL_ROWS)) {
        fprintf(stderr, "failed to spawn shell on PTY\n");
        term_renderer_free(renderer);
        term_free(terminal);
        return 1;
    }

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        posix_pty_close(&pty);
        term_renderer_free(renderer);
        term_free(terminal);
        return 1;
    }

    SDL_Window *window = SDL_CreateWindow(
        "aegis-term",
        term_renderer_pixel_width(renderer),
        term_renderer_pixel_height(renderer),
        SDL_WINDOW_RESIZABLE);
    if (window == NULL) {
        fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        posix_pty_close(&pty);
        term_renderer_free(renderer);
        term_free(terminal);
        return 1;
    }

    SDL_Renderer *sdl_renderer = SDL_CreateRenderer(window, SDL_SOFTWARE_RENDERER);
    SDL_Texture *texture = create_texture(sdl_renderer, renderer);
    if (sdl_renderer == NULL || texture == NULL) {
        fprintf(stderr, "SDL renderer setup failed: %s\n", SDL_GetError());
        SDL_DestroyTexture(texture);
        SDL_DestroyRenderer(sdl_renderer);
        SDL_DestroyWindow(window);
        SDL_Quit();
        posix_pty_close(&pty);
        term_renderer_free(renderer);
        term_free(terminal);
        return 1;
    }
    (void)SDL_StartTextInput(window);

    bool running = true;
    bool dirty = true;
    while (running) {
        SDL_Event event;
        bool have_event = SDL_WaitEventTimeout(&event, 8);
        do {
            if (!have_event) {
                break;
            }
            if (event.type == SDL_EVENT_QUIT) {
                running = false;
            } else if (event.type == SDL_EVENT_TEXT_INPUT) {
                write_bytes(&pty, event.text.text, strlen(event.text.text));
            } else if (event.type == SDL_EVENT_KEY_DOWN) {
                write_key(&pty, &event.key);
            } else if (event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
                int pixel_width = 0;
                int pixel_height = 0;
                if (SDL_GetWindowSizeInPixels(window, &pixel_width, &pixel_height)) {
                    uint16_t columns = (uint16_t)(pixel_width / term_renderer_cell_width(renderer));
                    uint16_t rows = (uint16_t)(pixel_height / term_renderer_cell_height(renderer));
                    if (columns < 4) columns = 4;
                    if (rows < 2) rows = 2;
                    if (columns > MAX_COLUMNS) columns = MAX_COLUMNS;
                    if (rows > MAX_ROWS) rows = MAX_ROWS;
                    if ((columns != term_columns(terminal) || rows != term_rows(terminal)) &&
                        term_resize(terminal, columns, rows) &&
                        term_renderer_resize(renderer, columns, rows)) {
                        posix_pty_resize(&pty, columns, rows);
                        SDL_DestroyTexture(texture);
                        texture = create_texture(sdl_renderer, renderer);
                        dirty = true;
                    }
                }
            }
            have_event = SDL_PollEvent(&event);
        } while (have_event);

        read_pty(terminal, &pty);
        uint32_t events = term_take_events(terminal);
        if ((events & (TERM_EVENT_SCREEN_CHANGED | TERM_EVENT_CURSOR_CHANGED)) != 0) {
            dirty = true;
        }
        if (posix_pty_child_exited(&pty)) {
            running = false;
        }
        if (dirty && texture != NULL) {
            present(sdl_renderer, texture, renderer, terminal);
            dirty = false;
        }
    }

    SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(sdl_renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    posix_pty_close(&pty);
    term_renderer_free(renderer);
    term_free(terminal);
    return 0;
}
