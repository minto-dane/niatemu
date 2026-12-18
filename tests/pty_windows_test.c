#include "platform/pty_windows.h"

#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "pty windows test failure %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        return 1; \
    } \
} while (0)

/* Drains the console output on a thread: reads block until data arrives or
   the console closes, exactly how the ui's output pump will consume it. */
typedef struct Reader {
    WindowsPty *pty;
    char *buffer;
    size_t capacity;
    size_t length;
    bool failed;
} Reader;

static DWORD WINAPI reader_main(LPVOID argument)
{
    Reader *reader = (Reader *)argument;
    for (;;) {
        char chunk[512];
        int amount = windows_pty_read(reader->pty, chunk, sizeof(chunk));
        if (amount < 0) {
            reader->failed = true;
            break;
        }
        if (amount == 0) break;
        if (reader->length + (size_t)amount <= reader->capacity) {
            memcpy(reader->buffer + reader->length, chunk, (size_t)amount);
            reader->length += (size_t)amount;
        }
    }
    return 0;
}

/* The console renders with VT sequences interleaved between characters, so
   text is matched after removing them (and other non-printing bytes). */
static void strip_vt(const char *source, size_t length, char *destination, size_t capacity)
{
    size_t out = 0;
    for (size_t i = 0; i < length && out + 1 < capacity; i++) {
        unsigned char byte = (unsigned char)source[i];
        if (byte == 0x1b) {
            i++;
            if (i < length && source[i] == '[') {
                i++;
                while (i < length && !(source[i] >= 0x40 && source[i] <= 0x7e)) i++;
            } else if (i < length && source[i] == ']') {
                i++;
                while (i + 1 < length && source[i] != 0x07 &&
                       !(source[i] == 0x1b && source[i + 1] == '\\')) i++;
                if (i < length && source[i] == 0x1b) i++;
            }
            continue;
        }
        if (byte < 0x20 && byte != '\n' && byte != '\t') continue;
        destination[out++] = (char)byte;
    }
    destination[out] = '\0';
}

static bool stream_contains(const Reader *reader, const char *needle)
{
    char *plain = (char *)malloc(reader->length + 1);
    if (plain == NULL) return false;
    strip_vt(reader->buffer, reader->length, plain, reader->length + 1);
    bool found = strstr(plain, needle) != NULL;
    free(plain);
    return found;
}

static HANDLE start_reader(Reader *reader)
{
    return CreateThread(NULL, 0, reader_main, reader, 0, NULL);
}

static bool join_reader(HANDLE thread)
{
    bool joined = WaitForSingleObject(thread, 10000) == WAIT_OBJECT_0;
    CloseHandle(thread);
    return joined;
}

int main(void)
{
    /* 1. one-shot command: output arrives through ConPTY, resize is accepted,
       the exit code is reaped and stop() ends the output stream */
    {
        static char collected[16384];
        WindowsPty *pty = windows_pty_new();
        CHECK(pty != NULL);
        CHECK(windows_pty_spawn(pty, "cmd.exe /c echo conpty-hello", 80, 24, NULL));
        CHECK(windows_pty_resize(pty, 100, 30));
        Reader reader = {.pty = pty, .buffer = collected, .capacity = sizeof(collected)};
        HANDLE thread = start_reader(&reader);
        CHECK(thread != NULL);
        unsigned exit_code = 1;
        CHECK(windows_pty_wait(pty, &exit_code));
        CHECK(exit_code == 0);
        windows_pty_stop(pty);
        CHECK(join_reader(thread));
        CHECK(!reader.failed);
        CHECK(stream_contains(&reader, "conpty-hello"));
        windows_pty_free(pty);
    }
    /* 2. interactive: what the application writes reaches the shell */
    {
        static char collected[16384];
        WindowsPty *pty = windows_pty_new();
        CHECK(pty != NULL);
        CHECK(windows_pty_spawn(pty, "cmd.exe", 80, 24, NULL));
        Reader reader = {.pty = pty, .buffer = collected, .capacity = sizeof(collected)};
        HANDLE thread = start_reader(&reader);
        CHECK(thread != NULL);
        const char *command = "echo written-ok\r\nexit\r\n";
        CHECK(windows_pty_write(pty, command, strlen(command)));
        unsigned exit_code = 1;
        CHECK(windows_pty_wait(pty, &exit_code));
        windows_pty_stop(pty);
        CHECK(join_reader(thread));
        CHECK(!reader.failed);
        CHECK(stream_contains(&reader, "written-ok"));
        windows_pty_free(pty);
    }
    /* 3. stopping a live shell terminates the whole job, including the
       grandchild a cmd /c wrapper spawns */
    {
        WindowsPty *pty = windows_pty_new();
        CHECK(pty != NULL);
        CHECK(windows_pty_spawn(pty, "cmd.exe /c ping -n 120 127.0.0.1", 80, 24, NULL));
        Sleep(500);
        windows_pty_stop(pty);
        unsigned exit_code = 0;
        CHECK(windows_pty_wait(pty, &exit_code));
        CHECK(exit_code != 0);
        windows_pty_free(pty);
    }
    return 0;
}
