#define WIN32_LEAN_AND_MEAN
#include "platform/appcontainer_windows.h"

#include <sddl.h>
#include <userenv.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

struct WindowsAppContainer {
    PSID sid;
    SECURITY_CAPABILITIES capabilities;
    SID_AND_ATTRIBUTES capability;
    PSID any_package;
    char sid_string[192];
    wchar_t name[128];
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

WindowsAppContainer *windows_appcontainer_open(const char *name, bool less_privileged)
{
    if (name == NULL || name[0] == '\0') return NULL;
    WindowsAppContainer *container = (WindowsAppContainer *)calloc(1, sizeof(*container));
    if (container == NULL) return NULL;
    wchar_t *wide_name = utf8_to_wide(name);
    if (wide_name == NULL) {
        free(container);
        return NULL;
    }
    (void)wcsncpy(container->name, wide_name, sizeof(container->name) / sizeof(container->name[0]) - 1u);
    wchar_t description[128];
    (void)swprintf(description, sizeof(description) / sizeof(description[0]),
                   L"niatemu sandbox %s", wide_name);
    PSID sid = NULL;
    HRESULT result = CreateAppContainerProfile(wide_name, wide_name, description, NULL, 0, &sid);
    if (result == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)) {
        result = DeriveAppContainerSidFromAppContainerName(wide_name, &sid);
    }
    free(wide_name);
    if (FAILED(result) || sid == NULL) {
        free(container);
        return NULL;
    }
    container->sid = sid;
    LPSTR sid_text = NULL;
    if (ConvertSidToStringSidA(sid, &sid_text)) {
        (void)snprintf(container->sid_string, sizeof(container->sid_string), "%s", sid_text);
        LocalFree(sid_text);
    }
    container->capabilities.AppContainerSid = container->sid;
    container->capabilities.CapabilityCount = 0;
    container->capabilities.Capabilities = NULL;
    if (less_privileged) {
        /* the only capability an LPAC has: "all application packages",
           which is what lets it load System32 DLLs while granting no
           network, file or device access */
        PSID any_package = NULL;
        SID_IDENTIFIER_AUTHORITY authority = SECURITY_APP_PACKAGE_AUTHORITY;
        if (AllocateAndInitializeSid(&authority, 2, SECURITY_APP_PACKAGE_BASE_RID,
                                    SECURITY_BUILTIN_PACKAGE_ANY_PACKAGE,
                                    0, 0, 0, 0, 0, 0, &any_package) && any_package != NULL) {
            container->any_package = any_package;
            container->capability.Sid = any_package;
            container->capability.Attributes = SE_GROUP_ENABLED;
            container->capabilities.CapabilityCount = 1;
            container->capabilities.Capabilities = &container->capability;
        }
    }
    return container;
}

void windows_appcontainer_close(WindowsAppContainer *container)
{
    if (container == NULL) return;
    (void)DeleteAppContainerProfile(container->name);
    if (container->any_package != NULL) FreeSid(container->any_package);
    if (container->sid != NULL) FreeSid(container->sid);
    free(container);
}

const SECURITY_CAPABILITIES *windows_appcontainer_capabilities(const WindowsAppContainer *container)
{
    return container != NULL ? &container->capabilities : NULL;
}

const char *windows_appcontainer_sid_string(const WindowsAppContainer *container)
{
    return container != NULL ? container->sid_string : "";
}
