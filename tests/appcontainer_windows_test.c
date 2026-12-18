#include "platform/appcontainer_windows.h"

#include <windows.h>
#include <aclapi.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "appcontainer test failure %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        return 1; \
    } \
} while (0)

/* Removes inherited access so the sandbox cannot read the secret through
   an "all application packages" entry the parent directory may carry. */
static bool restrict_to_current_user(const char *path)
{
    HANDLE token = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    DWORD size = 0;
    (void)GetTokenInformation(token, TokenUser, NULL, 0, &size);
    TOKEN_USER *user = (TOKEN_USER *)malloc(size);
    bool resolved = user != NULL && GetTokenInformation(token, TokenUser, user, size, &size);
    CloseHandle(token);
    if (!resolved) {
        free(user);
        return false;
    }
    EXPLICIT_ACCESS_A access;
    memset(&access, 0, sizeof(access));
    access.grfAccessPermissions = GENERIC_ALL;
    access.grfAccessMode = SET_ACCESS;
    access.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
    access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    access.Trustee.TrusteeType = TRUSTEE_IS_USER;
    access.Trustee.ptstrName = (LPSTR)user->User.Sid;
    PACL acl = NULL;
    /* the security api takes a mutable name for historical reasons */
    char mutable_path[MAX_PATH];
    (void)snprintf(mutable_path, sizeof(mutable_path), "%s", path);
    bool result = SetEntriesInAclA(1, &access, NULL, &acl) == ERROR_SUCCESS &&
                  SetNamedSecurityInfoA(mutable_path, SE_FILE_OBJECT,
                                        DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                        NULL, NULL, acl, NULL) == ERROR_SUCCESS;
    if (acl != NULL) LocalFree(acl);
    free(user);
    return result;
}

/* Runs a command inside the container with stdout/stderr captured.
   Returns the combined output (caller frees) or NULL. */
static char *run_in_container(const SECURITY_CAPABILITIES *capabilities,
                              const wchar_t *command_line, unsigned *exit_code,
                              DWORD *error_out)
{
    if (error_out != NULL) *error_out = 0;
    HANDLE read_end = INVALID_HANDLE_VALUE;
    HANDLE write_end = INVALID_HANDLE_VALUE;
    SECURITY_ATTRIBUTES inheritable = {
        .nLength = sizeof(SECURITY_ATTRIBUTES),
        .lpSecurityDescriptor = NULL,
        .bInheritHandle = TRUE,
    };
    if (!CreatePipe(&read_end, &write_end, &inheritable, 0)) return NULL;
    (void)SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOEXW startup;
    memset(&startup, 0, sizeof(startup));
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    /* with bInheritHandles a null standard handle is not accepted: give the
       child the NUL device as stdin */
    HANDLE null_input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    &inheritable, OPEN_EXISTING, 0, NULL);
    startup.StartupInfo.hStdInput = null_input;
    startup.StartupInfo.hStdOutput = write_end;
    startup.StartupInfo.hStdError = write_end;
    SIZE_T attribute_bytes = 0;
    (void)InitializeProcThreadAttributeList(NULL, 1, 0, &attribute_bytes);
    startup.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)malloc(attribute_bytes);
    bool attributes_ready = startup.lpAttributeList != NULL &&
        InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &attribute_bytes);
    SECURITY_CAPABILITIES mutable_capabilities = *capabilities;
    if (!attributes_ready ||
        !UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES,
                                   &mutable_capabilities, sizeof(mutable_capabilities), NULL, NULL)) {
        if (error_out != NULL) *error_out = GetLastError();
        if (attributes_ready) DeleteProcThreadAttributeList(startup.lpAttributeList);
        free(startup.lpAttributeList);
        CloseHandle(read_end);
        CloseHandle(write_end);
        if (null_input != NULL && null_input != INVALID_HANDLE_VALUE) CloseHandle(null_input);
        return NULL;
    }
    wchar_t command_copy[1024];
    (void)wcsncpy(command_copy, command_line, sizeof(command_copy) / sizeof(command_copy[0]) - 1u);
    PROCESS_INFORMATION info;
    memset(&info, 0, sizeof(info));
    BOOL created = CreateProcessW(NULL, command_copy, NULL, NULL, TRUE,
                                  EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
                                  NULL, NULL, &startup.StartupInfo, &info);
    DeleteProcThreadAttributeList(startup.lpAttributeList);
    free(startup.lpAttributeList);
    CloseHandle(write_end);
    if (null_input != NULL && null_input != INVALID_HANDLE_VALUE) CloseHandle(null_input);
    if (!created) {
        if (error_out != NULL) *error_out = GetLastError();
        CloseHandle(read_end);
        return NULL;
    }
    size_t capacity = 4096;
    size_t length = 0;
    char *output = (char *)malloc(capacity);
    if (output != NULL) {
        for (;;) {
            char chunk[256];
            DWORD amount = 0;
            if (!ReadFile(read_end, chunk, sizeof(chunk), &amount, NULL) || amount == 0) break;
            if (length + amount + 1u > capacity) {
                capacity *= 2u;
                char *grown = (char *)realloc(output, capacity);
                if (grown == NULL) break;
                output = grown;
            }
            memcpy(output + length, chunk, amount);
            length += amount;
        }
        output[length] = '\0';
    }
    (void)WaitForSingleObject(info.hProcess, 30000);
    if (exit_code != NULL) {
        DWORD code = 0;
        (void)GetExitCodeProcess(info.hProcess, &code);
        *exit_code = (unsigned)code;
    }
    CloseHandle(info.hProcess);
    CloseHandle(info.hThread);
    CloseHandle(read_end);
    return output;
}

int main(void)
{
    char secret_directory[MAX_PATH];
    char secret_path[MAX_PATH];
    DWORD temp_length = GetTempPathA(MAX_PATH, secret_directory);
    CHECK(temp_length > 0 && temp_length < MAX_PATH - 40);
    (void)snprintf(secret_directory + temp_length, MAX_PATH - temp_length,
                   "niatemu-container-secret-%lu", (unsigned long)GetCurrentProcessId());
    CHECK(CreateDirectoryA(secret_directory, NULL));
    CHECK(restrict_to_current_user(secret_directory));
    (void)snprintf(secret_path, MAX_PATH, "%s\\secret.txt", secret_directory);
    FILE *secret = fopen(secret_path, "w");
    CHECK(secret != NULL);
    fputs("TOP-SECRET-CONTENT\n", secret);
    fclose(secret);

    char name[80];
    (void)snprintf(name, sizeof(name), "niatemu-ci-sandbox-%lu", (unsigned long)GetCurrentProcessId());
    WindowsAppContainer *container = windows_appcontainer_open(name, true);
    CHECK(container != NULL);
    printf("appcontainer sid: %s\n", windows_appcontainer_sid_string(container));

    /* the container can execute a shell and its system DLLs. Which
       capability set a container needs is an OS detail: try the LPAC set
       ("all application packages" only) first, then a bare container, and
       report what the OS accepted. */
    unsigned exit_code = 1;
    DWORD error = 0;
    SECURITY_CAPABILITIES lpac = *windows_appcontainer_capabilities(container);
    SECURITY_CAPABILITIES plain = lpac;
    plain.CapabilityCount = 0;
    plain.Capabilities = NULL;
    char *output = run_in_container(&lpac, L"cmd.exe /c echo container-alive", &exit_code, &error);
    printf("lpac spawn: %s (error %lu)\n", output != NULL ? "created" : "failed", (unsigned long)error);
    SECURITY_CAPABILITIES working = lpac;
    if (output == NULL) {
        output = run_in_container(&plain, L"cmd.exe /c echo container-alive", &exit_code, &error);
        printf("plain spawn: %s (error %lu)\n", output != NULL ? "created" : "failed", (unsigned long)error);
        working = plain;
    }
    CHECK(output != NULL);
    printf("alive probe: %s\n", output);
    CHECK(strstr(output, "container-alive") != NULL);
    free(output);

    /* but it cannot read a file only the user may read */
    wchar_t wide_secret[MAX_PATH];
    CHECK(MultiByteToWideChar(CP_UTF8, 0, secret_path, -1, wide_secret, MAX_PATH) > 0);
    wchar_t command[512];
    (void)swprintf(command, sizeof(command) / sizeof(command[0]),
                   L"cmd.exe /c type \"%ls\"", wide_secret);
    output = run_in_container(&working, command, &exit_code, &error);
    CHECK(output != NULL);
    printf("secret read attempt: %s\n", output);
    CHECK(strstr(output, "TOP-SECRET-CONTENT") == NULL);
    free(output);

    windows_appcontainer_close(container);
    (void)DeleteFileA(secret_path);
    (void)RemoveDirectoryA(secret_directory);
    return 0;
}
