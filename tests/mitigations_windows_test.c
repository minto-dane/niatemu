#include "platform/mitigations_windows.h"

#include <windows.h>

#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "mitigation test failure %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        return 1; \
    } \
} while (0)

int main(void)
{
    char reason[256] = "";
    if (!windows_apply_mitigations(WINDOWS_SECURITY_PARSER, reason, sizeof(reason))) {
        fprintf(stderr, "required mitigation missing: %s\n", reason);
        return 1;
    }
    windows_report_mitigations(stdout);

    /* verify the policies are actually in effect, not just that the calls
       returned success */
    PROCESS_MITIGATION_DEP_POLICY dep;
    PROCESS_MITIGATION_ASLR_POLICY aslr;
    PROCESS_MITIGATION_STRICT_HANDLE_CHECK_POLICY strict;
    PROCESS_MITIGATION_EXTENSION_POINT_DISABLE_POLICY extension;
    PROCESS_MITIGATION_IMAGE_LOAD_POLICY images;
    PROCESS_MITIGATION_SYSTEM_CALL_DISABLE_POLICY win32k;
    memset(&dep, 0, sizeof(dep));
    memset(&aslr, 0, sizeof(aslr));
    memset(&strict, 0, sizeof(strict));
    memset(&extension, 0, sizeof(extension));
    memset(&images, 0, sizeof(images));
    memset(&win32k, 0, sizeof(win32k));
    HANDLE self = GetCurrentProcess();
    CHECK(GetProcessMitigationPolicy(self, ProcessDEPPolicy, &dep, sizeof(dep)) && dep.Enable);
    CHECK(GetProcessMitigationPolicy(self, ProcessASLRPolicy, &aslr, sizeof(aslr)) &&
          aslr.EnableForceRelocateImages && aslr.EnableHighEntropy);
    CHECK(GetProcessMitigationPolicy(self, ProcessStrictHandleCheckPolicy, &strict, sizeof(strict)) &&
          strict.RaiseExceptionOnInvalidHandleReference);
    CHECK(GetProcessMitigationPolicy(self, ProcessExtensionPointDisablePolicy, &extension, sizeof(extension)) &&
          extension.DisableExtensionPoints);
    CHECK(GetProcessMitigationPolicy(self, ProcessImageLoadPolicy, &images, sizeof(images)) &&
          images.NoRemoteImages && images.NoLowMandatoryLabelImages);
    CHECK(GetProcessMitigationPolicy(self, ProcessSystemCallDisablePolicy, &win32k, sizeof(win32k)) &&
          win32k.DisallowWin32kSystemCalls);

    /* no hidden extension point: a policy class outside the documented enum
       is rejected by the interface rather than silently honored */
    DWORD probe = 0;
    SetLastError(ERROR_SUCCESS);
    CHECK(!SetProcessMitigationPolicy((PROCESS_MITIGATION_POLICY)1000, &probe, sizeof(probe)));
    DWORD probe_error = GetLastError();
    CHECK(probe_error == ERROR_INVALID_PARAMETER || probe_error == ERROR_NOT_SUPPORTED);

    /* the ui profile must not disable win32k: it still renders the terminal */
    char ui_reason[256] = "";
    CHECK(windows_apply_mitigations(WINDOWS_SECURITY_UI, ui_reason, sizeof(ui_reason)));
    PROCESS_MITIGATION_SYSTEM_CALL_DISABLE_POLICY ui_win32k;
    memset(&ui_win32k, 0, sizeof(ui_win32k));
    CHECK(GetProcessMitigationPolicy(self, ProcessSystemCallDisablePolicy, &ui_win32k, sizeof(ui_win32k)));
    /* the parser profile already locked win32k down in this process, so the
       ui profile must leave that policy alone rather than try to undo it */
    CHECK(ui_win32k.DisallowWin32kSystemCalls);
    return 0;
}
