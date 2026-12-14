/* windows pty backend built on ConPTY — the same kernel facility windows
   terminal itself uses. the api surface mirrors pty_posix.h so the rest of
   the platform layer is agnostic; any shell executable (cmd, powershell,
   wsl.exe, ssh) is just a command line handed to CreateProcess, which is
   why arbitrary shells and wsl come for free.

   the conpty entry points are resolved dynamically from kernel32: the api
   shipped in windows 10 1809 and some toolchains (older mingw) still lack
   the declarations, and dynamic resolution also lets us fail cleanly on
   genuinely ancient windows instead of crashing at load time. */

/* conpty and the extended startup-info apis require targeting windows 10;
   older mingw defaults hide them behind the version gate. the runtime
   still validates availability dynamically, so this only affects which
   declarations are visible at compile time */
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif
#include "platform/pty_win32.h"

#ifdef _WIN32

#include <windows.h>
#include <string.h>
#include <stdlib.h>

/* ---- conpty types and dynamically resolved entry points ---------------

   mingw versions older than ~8.0 (and even some newer win32-target
   configurations) do not declare HPCON or the conpty api at all, which is
   fine because every entry point is resolved dynamically anyway — but the
   types are needed for the function pointer declarations, so supply them
   when the sdk headers do not. HPCON is documented as a opaque handle
   typedef'd to void*. */
#ifndef WINAPI_PARTITION_DESKTOP
/* not a reliable discriminator — use a direct feature probe below */
#endif
#if !defined(HPCON) && !defined(_HPCON_DEF)
typedef void *HPCON;
#define _HPCON_DEF 1
#endif


typedef HRESULT (WINAPI *CreatePseudoConsoleFn)(COORD, HANDLE, HANDLE, DWORD, HPCON *);
typedef HRESULT (WINAPI *ResizePseudoConsoleFn)(HPCON, COORD);
typedef void    (WINAPI *ClosePseudoConsoleFn)(HPCON);

static CreatePseudoConsoleFn  pCreatePseudoConsole = NULL;
static ResizePseudoConsoleFn  pResizePseudoConsole = NULL;
static ClosePseudoConsoleFn   pClosePseudoConsole = NULL;
static bool conpty_resolved = false;
static bool conpty_available = false;

static void resolve_conpty(void)
{
    if (conpty_resolved) return;
    conpty_resolved = true;
    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    if (kernel == NULL) return;
    pCreatePseudoConsole = (CreatePseudoConsoleFn)(void *)GetProcAddress(kernel, "CreatePseudoConsole");
    pResizePseudoConsole = (ResizePseudoConsoleFn)(void *)GetProcAddress(kernel, "ResizePseudoConsole");
    pClosePseudoConsole = (ClosePseudoConsoleFn)(void *)GetProcAddress(kernel, "ClosePseudoConsole");
    conpty_available = pCreatePseudoConsole != NULL && pResizePseudoConsole != NULL &&
                       pClosePseudoConsole != NULL;
}

#ifndef PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE
#define PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE 0x00020016
#endif

struct Win32Pty {
    HPCON conpty;
    HANDLE input_write;    /* we write shell input here */
    HANDLE output_read;    /* we read shell output here */
    HANDLE process;        /* child process handle */
    HANDLE thread;
    DWORD pid;
    bool exited;
};

bool win32_pty_supported(void)
{
    resolve_conpty();
    return conpty_available;
}

/* build a mutable copy of the command line — CreateProcessW may write into
   it, and the wide conversion of a utf-8/ansi string. input arrives as
   utf-8 from the rest of the codebase; windows shells expect unicode at
   the process boundary but bytes on the pipe, which conpty transcodes. */
static wchar_t *utf8_to_wide(const char *text)
{
    if (text == NULL) return NULL;
    int length = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    if (length <= 0) return NULL;
    wchar_t *wide = malloc((size_t)length * sizeof(wchar_t));
    if (wide == NULL) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, length) != length) {
        free(wide);
        return NULL;
    }
    return wide;
}

static bool spawn_command_line(Win32Pty *pty, const wchar_t *command_line,
                               const char *working_directory, uint16_t columns, uint16_t rows)
{
    resolve_conpty();
    if (!conpty_available) return false;
    memset(pty, 0, sizeof(*pty));
    pty->conpty = NULL;

    HANDLE pipe_input_read = NULL;
    HANDLE pipe_output_write = NULL;
    SECURITY_ATTRIBUTES security = {sizeof(security), NULL, TRUE};
    if (!CreatePipe(&pipe_input_read, &pty->input_write, &security, 0)) return false;
    if (!CreatePipe(&pty->output_read, &pipe_output_write, &security, 0)) {
        CloseHandle(pipe_input_read);
        CloseHandle(pty->input_write);
        return false;
    }
    /* the child must not inherit our pipe ends — only conpty's. inheriting
       both directions would keep the pipe open after the shell exits and
       defeat eof detection. */
    SetHandleInformation(pty->input_write, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(pty->output_read, HANDLE_FLAG_INHERIT, 0);

    COORD size = {(SHORT)columns, (SHORT)rows};
    if (pCreatePseudoConsole(size, pipe_input_read, pipe_output_write, 0, &pty->conpty) != S_OK) {
        CloseHandle(pipe_input_read);
        CloseHandle(pipe_output_write);
        CloseHandle(pty->input_write);
        CloseHandle(pty->output_read);
        return false;
    }
    /* conpty owns the child-facing ends now */
    CloseHandle(pipe_input_read);
    CloseHandle(pipe_output_write);

    /* extended startup info with the pseudoconsole attribute — this is what
       makes the child a conpty client instead of a plain pipe consumer */
    SIZE_T attribute_size = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &attribute_size);
    STARTUPINFOEXW startup;
    memset(&startup, 0, sizeof(startup));
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = malloc(attribute_size);
    if (startup.lpAttributeList == NULL) goto fail;
    if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &attribute_size)) goto fail_list;
    if (!UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
                                   pty->conpty, sizeof(pty->conpty), NULL, NULL)) goto fail_list;

    wchar_t *mutable_command = _wcsdup(command_line);
    wchar_t *wide_cwd = utf8_to_wide(working_directory != NULL ? working_directory : "");
    PROCESS_INFORMATION process;
    memset(&process, 0, sizeof(process));
    BOOL created = mutable_command != NULL &&
        CreateProcessW(NULL, mutable_command, NULL, NULL, FALSE,
                       EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
                       NULL, wide_cwd != NULL && wide_cwd[0] != 0 ? wide_cwd : NULL,
                       &startup.StartupInfo, &process);
    free(mutable_command);
    free(wide_cwd);
    DeleteProcThreadAttributeList(startup.lpAttributeList);
    free(startup.lpAttributeList);
    if (!created) goto fail;

    pty->process = process.hProcess;
    pty->thread = process.hThread;
    pty->pid = process.dwProcessId;
    pty->exited = false;
    return true;

fail_list:
    free(startup.lpAttributeList);
fail:
    pClosePseudoConsole(pty->conpty);
    CloseHandle(pty->input_write);
    CloseHandle(pty->output_read);
    return false;
}

bool win32_pty_spawn(Win32Pty *pty, const char *shell, uint16_t columns, uint16_t rows)
{
    return win32_pty_spawn_cwd(pty, shell, columns, rows, NULL);
}

bool win32_pty_spawn_cwd(Win32Pty *pty, const char *shell, uint16_t columns, uint16_t rows,
                         const char *working_directory)
{
    wchar_t *wide = utf8_to_wide(shell);
    if (wide == NULL) return false;
    bool result = spawn_command_line(pty, wide, working_directory, columns, rows);
    free(wide);
    return result;
}

bool win32_pty_spawn_command(Win32Pty *pty, const char *command, uint16_t columns, uint16_t rows,
                             const char *working_directory)
{
    /* identical to spawn_cwd on windows: a command line IS the shell
       invocation — cmd/powershell/wsl all take their arguments inline */
    return win32_pty_spawn_cwd(pty, command, columns, rows, working_directory);
}

ssize_t win32_pty_read(Win32Pty *pty, uint8_t *buffer, size_t capacity)
{
    DWORD available = 0;
    if (!PeekNamedPipe(pty->output_read, NULL, 0, NULL, &available, NULL)) return -1;
    if (available == 0) return 0;
    DWORD wanted = (DWORD)(capacity < (size_t)available ? capacity : (size_t)available);
    DWORD done = 0;
    if (!ReadFile(pty->output_read, buffer, wanted, &done, NULL)) return -1;
    return (ssize_t)done;
}

ssize_t win32_pty_write(Win32Pty *pty, const uint8_t *buffer, size_t length)
{
    DWORD done = 0;
    if (!WriteFile(pty->input_write, buffer, (DWORD)length, &done, NULL)) return -1;
    return (ssize_t)done;
}

void win32_pty_resize(Win32Pty *pty, uint16_t columns, uint16_t rows)
{
    if (pty->conpty != NULL) {
        COORD size = {(SHORT)columns, (SHORT)rows};
        pResizePseudoConsole(pty->conpty, size);
    }
}

bool win32_pty_child_exited(Win32Pty *pty)
{
    if (pty->exited) return true;
    if (pty->process == NULL) return true;
    if (WaitForSingleObject(pty->process, 0) == WAIT_OBJECT_0) {
        pty->exited = true;
        return true;
    }
    return false;
}

void win32_pty_close(Win32Pty *pty)
{
    if (pty->conpty != NULL) pClosePseudoConsole(pty->conpty);
    if (pty->input_write != NULL) CloseHandle(pty->input_write);
    if (pty->output_read != NULL) CloseHandle(pty->output_read);
    if (pty->process != NULL) {
        /* closing the pseudoconsole already signals the child; terminate
           only as a fallback so no shell outlives its terminal */
        if (WaitForSingleObject(pty->process, 200) != WAIT_OBJECT_0) {
            TerminateProcess(pty->process, 1);
        }
        CloseHandle(pty->process);
    }
    if (pty->thread != NULL) CloseHandle(pty->thread);
    memset(pty, 0, sizeof(*pty));
}

#endif /* _WIN32 */
