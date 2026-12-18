#define WIN32_LEAN_AND_MEAN
#include "platform/pty_windows.h"

#include <windows.h>

#include <stdlib.h>
#include <string.h>

struct WindowsPty {
    HPCON console;
    HANDLE input_write;   /* application -> shell */
    HANDLE output_read;   /* shell -> application */
    HANDLE process;
    DWORD process_id;
    HANDLE job;
    bool console_open;
    bool process_open;
    bool job_open;
};

static wchar_t *utf8_to_wide(const char *text)
{
    if (text == NULL) return NULL;
    int length = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    if (length <= 0) return NULL;
    wchar_t *wide = (wchar_t *)malloc((size_t)length * sizeof(wchar_t));
    if (wide == NULL) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, length) <= 0) {
        free(wide);
        return NULL;
    }
    return wide;
}

WindowsPty *windows_pty_new(void)
{
    WindowsPty *pty = (WindowsPty *)calloc(1, sizeof(*pty));
    if (pty == NULL) return NULL;
    pty->input_write = INVALID_HANDLE_VALUE;
    pty->output_read = INVALID_HANDLE_VALUE;
    return pty;
}

/* Kill-on-close job for the shell tree. CI runners already put every process
   in a job; nested jobs are fine on Windows 8+ unless the outer job forbids
   it, in which case the caller still has TerminateProcess as a fallback. */
static bool assign_kill_on_close_job(WindowsPty *pty)
{
    HANDLE job = CreateJobObjectW(NULL, NULL);
    if (job == NULL) return false;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits;
    memset(&limits, 0, sizeof(limits));
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) ||
        !AssignProcessToJobObject(job, pty->process)) {
        CloseHandle(job);
        return false;
    }
    pty->job = job;
    pty->job_open = true;
    return true;
}

bool windows_pty_spawn(WindowsPty *pty, const char *command_line,
                       uint16_t columns, uint16_t rows,
                       const char *working_directory)
{
    if (pty == NULL || command_line == NULL || pty->console_open || pty->process_open) return false;
    wchar_t *wide_command = utf8_to_wide(command_line);
    wchar_t *wide_directory = utf8_to_wide(working_directory);
    if (wide_command == NULL) {
        free(wide_directory);
        return false;
    }
    bool result = false;
    HANDLE input_read = INVALID_HANDLE_VALUE;
    HANDLE output_write = INVALID_HANDLE_VALUE;
    /* ConPTY duplicates the console ends itself, so nothing needs to be
       inheritable and the shell is created with bInheritHandles = FALSE:
       it receives no handle from this process at all. */
    if (!CreatePipe(&input_read, &pty->input_write, NULL, 0) ||
        !CreatePipe(&pty->output_read, &output_write, NULL, 0)) {
        goto cleanup;
    }
    COORD size = {.X = (SHORT)columns, .Y = (SHORT)rows};
    if (FAILED(CreatePseudoConsole(size, input_read, output_write, 0, &pty->console))) {
        goto cleanup;
    }
    pty->console_open = true;

    STARTUPINFOEXW startup;
    memset(&startup, 0, sizeof(startup));
    startup.StartupInfo.cb = sizeof(startup);
    /* standard handles are inherited even with bInheritHandles = FALSE
       unless STARTF_USESTDHANDLES says otherwise. a null standard handle is
       then filled in by the console host with the pseudoconsole's own
       handles: anything else here (the ui's pipes, or a crash-log file)
       would become the shell's stdout/stderr and bypass the terminal. */
    startup.StartupInfo.dwFlags |= STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = NULL;
    startup.StartupInfo.hStdOutput = NULL;
    startup.StartupInfo.hStdError = NULL;
    SIZE_T attribute_bytes = 0;
    (void)InitializeProcThreadAttributeList(NULL, 1, 0, &attribute_bytes);
    startup.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)malloc(attribute_bytes);
    /* DeleteProcThreadAttributeList on a list whose initialization failed
       would read uninitialized memory: track the state explicitly */
    bool attributes_ready = startup.lpAttributeList != NULL &&
        InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &attribute_bytes);
    if (!attributes_ready ||
        !UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
                                   pty->console, sizeof(pty->console), NULL, NULL)) {
        if (attributes_ready) {
            DeleteProcThreadAttributeList(startup.lpAttributeList);
        }
        free(startup.lpAttributeList);
        goto cleanup;
    }
    PROCESS_INFORMATION info;
    memset(&info, 0, sizeof(info));
    /* suspended first: the job must contain the shell before it can run and
       spawn grandchildren that would escape it */
    BOOL created = CreateProcessW(NULL, wide_command, NULL, NULL, FALSE,
                                  EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED |
                                      CREATE_UNICODE_ENVIRONMENT,
                                  NULL, wide_directory, &startup.StartupInfo, &info);
    DeleteProcThreadAttributeList(startup.lpAttributeList);
    free(startup.lpAttributeList);
    if (!created) {
        goto cleanup;
    }
    pty->process = info.hProcess;
    pty->process_id = info.dwProcessId;
    pty->process_open = true;
    (void)assign_kill_on_close_job(pty);
    (void)ResumeThread(info.hThread);
    CloseHandle(info.hThread);
    result = true;

cleanup:
    if (!result) {
        if (pty->console_open) {
            ClosePseudoConsole(pty->console);
            pty->console_open = false;
        }
        if (pty->input_write != INVALID_HANDLE_VALUE) {
            CloseHandle(pty->input_write);
            pty->input_write = INVALID_HANDLE_VALUE;
        }
        if (pty->output_read != INVALID_HANDLE_VALUE) {
            CloseHandle(pty->output_read);
            pty->output_read = INVALID_HANDLE_VALUE;
        }
    }
    if (input_read != INVALID_HANDLE_VALUE) CloseHandle(input_read);
    if (output_write != INVALID_HANDLE_VALUE) CloseHandle(output_write);
    free(wide_command);
    free(wide_directory);
    return result;
}

int windows_pty_read(WindowsPty *pty, void *buffer, size_t length)
{
    if (pty == NULL || buffer == NULL || length == 0 ||
        pty->output_read == INVALID_HANDLE_VALUE) {
        return -1;
    }
    DWORD request = length > (size_t)0x7fffffffu ? 0x7fffffffu : (DWORD)length;
    DWORD read = 0;
    if (!ReadFile(pty->output_read, buffer, request, &read, NULL)) {
        DWORD error = GetLastError();
        /* the console closed: that is a normal end of output */
        if (error == ERROR_BROKEN_PIPE || error == ERROR_NO_DATA ||
            error == ERROR_OPERATION_ABORTED || error == ERROR_INVALID_HANDLE) {
            return 0;
        }
        return -1;
    }
    return (int)read;
}

bool windows_pty_write(WindowsPty *pty, const void *data, size_t length)
{
    if (pty == NULL || data == NULL || pty->input_write == INVALID_HANDLE_VALUE) return false;
    const uint8_t *bytes = (const uint8_t *)data;
    size_t written = 0;
    while (written < length) {
        DWORD chunk = length - written > (size_t)0x7fffffffu ? 0x7fffffffu : (DWORD)(length - written);
        DWORD amount = 0;
        if (!WriteFile(pty->input_write, bytes + written, chunk, &amount, NULL) || amount == 0) {
            return false;
        }
        written += amount;
    }
    return true;
}

bool windows_pty_resize(WindowsPty *pty, uint16_t columns, uint16_t rows)
{
    if (pty == NULL || !pty->console_open) return false;
    COORD size = {.X = (SHORT)columns, .Y = (SHORT)rows};
    return SUCCEEDED(ResizePseudoConsole(pty->console, size));
}

bool windows_pty_wait(WindowsPty *pty, unsigned *exit_code)
{
    if (pty == NULL || !pty->process_open) return false;
    DWORD code = 0;
    if (WaitForSingleObject(pty->process, INFINITE) != WAIT_OBJECT_0 ||
        !GetExitCodeProcess(pty->process, &code)) {
        return false;
    }
    if (exit_code != NULL) *exit_code = (unsigned)code;
    return true;
}

void windows_pty_stop(WindowsPty *pty)
{
    if (pty == NULL) return;
    /* terminate the tree first: ClosePseudoConsole waits for its client to
       exit, and a shell blocked on a full output pipe would deadlock it */
    if (pty->job_open) {
        (void)TerminateJobObject(pty->job, 1);
    } else if (pty->process_open) {
        (void)TerminateProcess(pty->process, 1);
    }
    if (pty->process_open) {
        (void)WaitForSingleObject(pty->process, 5000);
    }
    if (pty->console_open) {
        /* closes the console's pipe ends: a reader blocked in
           windows_pty_read returns 0 from here on */
        ClosePseudoConsole(pty->console);
        pty->console_open = false;
    }
    if (pty->input_write != INVALID_HANDLE_VALUE) {
        CloseHandle(pty->input_write);
        pty->input_write = INVALID_HANDLE_VALUE;
    }
}

void windows_pty_free(WindowsPty *pty)
{
    if (pty == NULL) return;
    windows_pty_stop(pty);
    /* only after every reader has joined: these handles may be in use */
    if (pty->output_read != INVALID_HANDLE_VALUE) {
        CloseHandle(pty->output_read);
        pty->output_read = INVALID_HANDLE_VALUE;
    }
    if (pty->process_open) {
        CloseHandle(pty->process);
        pty->process = NULL;
        pty->process_open = false;
    }
    if (pty->job_open) {
        CloseHandle(pty->job);
        pty->job = NULL;
        pty->job_open = false;
    }
    free(pty);
}
