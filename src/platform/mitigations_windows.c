#define WIN32_LEAN_AND_MEAN
#include "platform/mitigations_windows.h"

#include <windows.h>

#include <stdio.h>
#include <string.h>

/* Every policy below is a documented PROCESS_MITIGATION_POLICY:
   https://learn.microsoft.com/windows/win32/api/winnt/ne-winnt-process_mitigation_policy
   "Required" means the profile's threat model depends on it; optional ones
   are still attempted, because a policy that the OS or binary cannot support
   must not silently turn into no protection at all. */

typedef struct ApplyState {
    char *reason;
    size_t reason_size;
    bool failed_required;
} ApplyState;

/* Optional policy: attempt it, ignore the outcome. The report shows what
   actually took effect. */
static void apply_policy(PROCESS_MITIGATION_POLICY policy, void *info,
                         size_t size)
{
    (void)SetProcessMitigationPolicy(policy, info, size);
}

/* Required policy: what matters is that the protection is in effect, not
   that this call changed it. DEP, for instance, is usually enabled
   permanently by the image or the system already, and asking for it again
   returns ERROR_NOT_SUPPORTED while the protection is fully there. So the
   policy is set (best effort) and then queried; only a protection that is
   really absent fails the profile. */
static void require_policy(ApplyState *state, PROCESS_MITIGATION_POLICY policy,
                           void *info, size_t size, const char *name,
                           bool (*enabled)(const void *))
{
    DWORD error = 0;
    if (!SetProcessMitigationPolicy(policy, info, size)) {
        error = GetLastError();
    }
    if (GetProcessMitigationPolicy(GetCurrentProcess(), policy, info, size) && enabled(info)) {
        return;
    }
    if (!state->failed_required) {
        state->failed_required = true;
        (void)snprintf(state->reason, state->reason_size,
                       "%s not in effect (set error %lu)", name, (unsigned long)error);
    }
}

static bool dep_enabled(const void *info)
{
    return ((const PROCESS_MITIGATION_DEP_POLICY *)info)->Enable != 0;
}

static bool aslr_enabled(const void *info)
{
    const PROCESS_MITIGATION_ASLR_POLICY *policy = (const PROCESS_MITIGATION_ASLR_POLICY *)info;
    return policy->EnableBottomUpRandomization != 0 &&
           policy->EnableForceRelocateImages != 0 &&
           policy->EnableHighEntropy != 0;
}

static bool strict_handle_enabled(const void *info)
{
    return ((const PROCESS_MITIGATION_STRICT_HANDLE_CHECK_POLICY *)info)->RaiseExceptionOnInvalidHandleReference != 0;
}

static bool extension_points_disabled(const void *info)
{
    return ((const PROCESS_MITIGATION_EXTENSION_POINT_DISABLE_POLICY *)info)->DisableExtensionPoints != 0;
}

static bool image_load_restricted(const void *info)
{
    const PROCESS_MITIGATION_IMAGE_LOAD_POLICY *policy = (const PROCESS_MITIGATION_IMAGE_LOAD_POLICY *)info;
    return policy->NoRemoteImages != 0 && policy->NoLowMandatoryLabelImages != 0;
}

static bool sehop_enabled(const void *info)
{
    return ((const PROCESS_MITIGATION_SEHOP_POLICY *)info)->EnableSehop != 0;
}

static bool redirection_trust_enforced(const void *info)
{
    return ((const PROCESS_MITIGATION_REDIRECTION_TRUST_POLICY *)info)->EnforceRedirectionTrust != 0;
}

static bool win32k_disabled(const void *info)
{
    return ((const PROCESS_MITIGATION_SYSTEM_CALL_DISABLE_POLICY *)info)->DisallowWin32kSystemCalls != 0;
}

/* Activation context trust has no struct in older SDKs; the layout is one
   DWORD of flags as documented for ProcessActivationContextTrustPolicy. */
typedef struct ActivationContextTrustPolicy {
    DWORD EnableActCtxTrust : 1;
    DWORD AuditActCtxTrust : 1;
    DWORD ReservedFlags : 30;
} ActivationContextTrustPolicy;

bool windows_apply_mitigations(WindowsSecurityProfile profile,
                               char *reason, size_t reason_size)
{
    if (reason != NULL && reason_size > 0) reason[0] = '\0';
    ApplyState state = {.reason = reason, .reason_size = reason_size, .failed_required = false};
    bool helper = profile == WINDOWS_SECURITY_PARSER || profile == WINDOWS_SECURITY_IMAGE_DECODER;

    /* DLL planting: a bare-name load may only be satisfied from System32
       and, for the ui, its own installation directory (the ui ships SDL3
       and fcft next to the executable). this is the runtime half of the
       /DEPENDENTLOADFLAG linker switch. required: a terminal that loads
       an attacker's DLL from the current directory is exploited. */
    DWORD search = LOAD_LIBRARY_SEARCH_SYSTEM32;
    if (!helper) search |= LOAD_LIBRARY_SEARCH_APPLICATION_DIR;
    if (!SetDefaultDllDirectories(search) && !state.failed_required) {
        state.failed_required = true;
        (void)snprintf(state.reason, state.reason_size, "dll search path failed: %lu",
                       (unsigned long)GetLastError());
    }

    /* heap metadata corruption is fatal instead of usable */
    (void)HeapSetInformation(NULL, HeapEnableTerminationOnCorruption, NULL, 0);

    /* no error dialogs: a modal box would block the ui and paint paths or
       contents on the user's screen from a hostile input */
    (void)SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX |
                       SEM_NOOPENFILEERRORBOX);

    /* data execution prevention */
    PROCESS_MITIGATION_DEP_POLICY dep;
    memset(&dep, 0, sizeof(dep));
    dep.Enable = 1;
    dep.Permanent = 1;
    require_policy(&state, ProcessDEPPolicy, &dep, sizeof(dep), "dep", dep_enabled);

    /* address space layout randomization: forced relocation, high entropy
       and no stripped images make remote address prediction useless */
    PROCESS_MITIGATION_ASLR_POLICY aslr;
    memset(&aslr, 0, sizeof(aslr));
    aslr.EnableBottomUpRandomization = 1;
    aslr.EnableForceRelocateImages = 1;
    aslr.EnableHighEntropy = 1;
    aslr.DisallowStrippedImages = 1;
    require_policy(&state, ProcessASLRPolicy, &aslr, sizeof(aslr), "aslr", aslr_enabled);

    /* an invalid handle is a bug or a corrupted state: make it fatal */
    PROCESS_MITIGATION_STRICT_HANDLE_CHECK_POLICY strict;
    memset(&strict, 0, sizeof(strict));
    strict.RaiseExceptionOnInvalidHandleReference = 1;
    strict.HandleExceptionsPermanentlyEnabled = 1;
    require_policy(&state, ProcessStrictHandleCheckPolicy, &strict, sizeof(strict), "strict_handle", strict_handle_enabled);

    /* no legacy extension points (AppInit, IME hooks, ...) injected */
    PROCESS_MITIGATION_EXTENSION_POINT_DISABLE_POLICY extension;
    memset(&extension, 0, sizeof(extension));
    extension.DisableExtensionPoints = 1;
    require_policy(&state, ProcessExtensionPointDisablePolicy, &extension, sizeof(extension),
                   "extension_points", extension_points_disabled);

    PROCESS_MITIGATION_IMAGE_LOAD_POLICY images;
    memset(&images, 0, sizeof(images));
    images.NoRemoteImages = 1;
    images.NoLowMandatoryLabelImages = 1;
    images.PreferSystem32Images = 1;
    require_policy(&state, ProcessImageLoadPolicy, &images, sizeof(images), "image_load", image_load_restricted);

    PROCESS_MITIGATION_SEHOP_POLICY sehop;
    memset(&sehop, 0, sizeof(sehop));
    sehop.EnableSehop = 1;
    require_policy(&state, ProcessSEHOPPolicy, &sehop, sizeof(sehop), "sehop", sehop_enabled);

    /* hardlinks/junctions cannot redirect loads out of the install dir */
    PROCESS_MITIGATION_REDIRECTION_TRUST_POLICY redirection;
    memset(&redirection, 0, sizeof(redirection));
    redirection.EnforceRedirectionTrust = 1;
    require_policy(&state, ProcessRedirectionTrustPolicy, &redirection, sizeof(redirection),
                   "redirection_trust", redirection_trust_enforced);

    /* spectre-style side channel hardening: export/import address filters and
       ROP gadget checks in the unwinder path */
    PROCESS_MITIGATION_SIDE_CHANNEL_ISOLATION_POLICY sidechannel;
    memset(&sidechannel, 0, sizeof(sidechannel));
    sidechannel.SmtBranchTargetIsolation = 1;
    sidechannel.IsolateSecurityDomain = 1;
    sidechannel.DisablePageCombine = 1;
    sidechannel.SpeculativeStoreBypassDisable = 1;
#ifdef NIATEMU_WINDOWS_SDK_SPECTRE_ROP
    /* only present in newer SDK headers; configured by a compile check in
       meson.build so the same source builds against the oldest supported */
    sidechannel.EnableExportAddressFilter = 1;
    sidechannel.EnableExportAddressFilterPlus = 1;
    sidechannel.EnableImportAddressFilter = 1;
    sidechannel.EnableRopStackPivot = 1;
    sidechannel.EnableRopCallerCheck = 1;
    sidechannel.EnableRopSimExec = 1;
#endif
    apply_policy(ProcessSideChannelIsolationPolicy, &sidechannel, sizeof(sidechannel));

    PROCESS_MITIGATION_CONTROL_FLOW_GUARD_POLICY cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.EnableControlFlowGuard = 1;
    cfg.EnableExportSuppression = 1;
    cfg.StrictMode = 1;
    apply_policy(ProcessControlFlowGuardPolicy, &cfg, sizeof(cfg));

    PROCESS_MITIGATION_USER_SHADOW_STACK_POLICY shadow;
    memset(&shadow, 0, sizeof(shadow));
    shadow.EnableUserShadowStack = 1;
    shadow.SetContextIpValidation = 1;
    shadow.EnableUserShadowStackStrictMode = 1;
    apply_policy(ProcessUserShadowStackPolicy, &shadow, sizeof(shadow));

#ifdef NIATEMU_WINDOWS_SDK_ACTCTX_TRUST
    ActivationContextTrustPolicy actctx;
    memset(&actctx, 0, sizeof(actctx));
    actctx.EnableActCtxTrust = 1;
    apply_policy(ProcessActivationContextTrustPolicy, &actctx, sizeof(actctx));
#endif

    if (helper) {
        /* a headless data processor never needs the window system */
        PROCESS_MITIGATION_SYSTEM_CALL_DISABLE_POLICY win32k;
        memset(&win32k, 0, sizeof(win32k));
        win32k.DisallowWin32kSystemCalls = 1;
        require_policy(&state, ProcessSystemCallDisablePolicy, &win32k, sizeof(win32k),
                       "win32k_lockdown", win32k_disabled);
        /* and it never needs a font it did not get from the font broker */
        PROCESS_MITIGATION_FONT_DISABLE_POLICY fonts;
        memset(&fonts, 0, sizeof(fonts));
        fonts.DisableNonSystemFonts = 1;
        apply_policy(ProcessFontDisablePolicy, &fonts, sizeof(fonts));
        /* only Microsoft-signed modules may load into the helper */
        PROCESS_MITIGATION_BINARY_SIGNATURE_POLICY signature;
        memset(&signature, 0, sizeof(signature));
        signature.MicrosoftSignedOnly = 1;
        apply_policy(ProcessSignaturePolicy, &signature, sizeof(signature));
    }
    if (profile == WINDOWS_SECURITY_IMAGE_DECODER) {
        PROCESS_MITIGATION_CHILD_PROCESS_POLICY children;
        memset(&children, 0, sizeof(children));
        children.NoChildProcessCreation = 1;
        apply_policy(ProcessChildProcessPolicy, &children, sizeof(children));
    }

    /* arbitrary code guard last: it forbids new executable memory, so
       everything that allocates it (runtime init, library loading) must have
       finished first */
    PROCESS_MITIGATION_DYNAMIC_CODE_POLICY dynamic;
    memset(&dynamic, 0, sizeof(dynamic));
    dynamic.ProhibitDynamicCode = 1;
    apply_policy(ProcessDynamicCodePolicy, &dynamic, sizeof(dynamic));

    return !state.failed_required;
}

typedef enum ReportState { REPORT_OFF, REPORT_ON, REPORT_UNAVAILABLE } ReportState;

static ReportState query_policy(PROCESS_MITIGATION_POLICY policy, void *info, size_t size)
{
    if (!GetProcessMitigationPolicy(GetCurrentProcess(), policy, info, size)) {
        return REPORT_UNAVAILABLE;
    }
    return REPORT_ON;
}

static const char *flag_name(ReportState state, unsigned flags)
{
    if (state == REPORT_UNAVAILABLE) return "n/a";
    if (state == REPORT_OFF) return "off";
    return flags != 0 ? "on" : "off";
}

void windows_report_mitigations(FILE *stream)
{
    if (stream == NULL) return;
    PROCESS_MITIGATION_DEP_POLICY dep;
    PROCESS_MITIGATION_ASLR_POLICY aslr;
    PROCESS_MITIGATION_STRICT_HANDLE_CHECK_POLICY strict;
    PROCESS_MITIGATION_EXTENSION_POINT_DISABLE_POLICY extension;
    PROCESS_MITIGATION_IMAGE_LOAD_POLICY images;
    PROCESS_MITIGATION_SEHOP_POLICY sehop;
    PROCESS_MITIGATION_REDIRECTION_TRUST_POLICY redirection;
    PROCESS_MITIGATION_SIDE_CHANNEL_ISOLATION_POLICY sidechannel;
    PROCESS_MITIGATION_CONTROL_FLOW_GUARD_POLICY cfg;
    PROCESS_MITIGATION_USER_SHADOW_STACK_POLICY shadow;
    PROCESS_MITIGATION_SYSTEM_CALL_DISABLE_POLICY win32k;
    PROCESS_MITIGATION_FONT_DISABLE_POLICY fonts;
    PROCESS_MITIGATION_BINARY_SIGNATURE_POLICY signature;
    PROCESS_MITIGATION_CHILD_PROCESS_POLICY children;
    PROCESS_MITIGATION_DYNAMIC_CODE_POLICY dynamic;
    memset(&dep, 0, sizeof(dep));
    memset(&aslr, 0, sizeof(aslr));
    memset(&strict, 0, sizeof(strict));
    memset(&extension, 0, sizeof(extension));
    memset(&images, 0, sizeof(images));
    memset(&sehop, 0, sizeof(sehop));
    memset(&redirection, 0, sizeof(redirection));
    memset(&sidechannel, 0, sizeof(sidechannel));
    memset(&cfg, 0, sizeof(cfg));
    memset(&shadow, 0, sizeof(shadow));
    memset(&win32k, 0, sizeof(win32k));
    memset(&fonts, 0, sizeof(fonts));
    memset(&signature, 0, sizeof(signature));
    memset(&children, 0, sizeof(children));
    memset(&dynamic, 0, sizeof(dynamic));

    ReportState dep_state = query_policy(ProcessDEPPolicy, &dep, sizeof(dep));
    ReportState aslr_state = query_policy(ProcessASLRPolicy, &aslr, sizeof(aslr));
    ReportState strict_state = query_policy(ProcessStrictHandleCheckPolicy, &strict, sizeof(strict));
    ReportState extension_state = query_policy(ProcessExtensionPointDisablePolicy, &extension, sizeof(extension));
    ReportState images_state = query_policy(ProcessImageLoadPolicy, &images, sizeof(images));
    ReportState sehop_state = query_policy(ProcessSEHOPPolicy, &sehop, sizeof(sehop));
    ReportState redirection_state = query_policy(ProcessRedirectionTrustPolicy, &redirection, sizeof(redirection));
    ReportState sidechannel_state = query_policy(ProcessSideChannelIsolationPolicy, &sidechannel, sizeof(sidechannel));
    ReportState cfg_state = query_policy(ProcessControlFlowGuardPolicy, &cfg, sizeof(cfg));
    ReportState shadow_state = query_policy(ProcessUserShadowStackPolicy, &shadow, sizeof(shadow));
    ReportState win32k_state = query_policy(ProcessSystemCallDisablePolicy, &win32k, sizeof(win32k));
    ReportState fonts_state = query_policy(ProcessFontDisablePolicy, &fonts, sizeof(fonts));
    ReportState signature_state = query_policy(ProcessSignaturePolicy, &signature, sizeof(signature));
    ReportState children_state = query_policy(ProcessChildProcessPolicy, &children, sizeof(children));
    ReportState dynamic_state = query_policy(ProcessDynamicCodePolicy, &dynamic, sizeof(dynamic));

    (void)fprintf(stream,
                  "dep=%s aslr=%s aslr_high_entropy=%s aslr_force_relocate=%s "
                  "strict_handle=%s extension_points=%s image_load=%s sehop=%s "
                  "redirection_trust=%s spectre_isolated=%s cfg=%s cet_shadow_stack=%s "
                  "win32k_lockdown=%s fonts_restricted=%s microsoft_signed_only=%s "
                  "no_child_processes=%s acg=%s\n",
                  flag_name(dep_state, dep.Enable),
                  flag_name(aslr_state, aslr.EnableBottomUpRandomization),
                  flag_name(aslr_state, aslr.EnableHighEntropy),
                  flag_name(aslr_state, aslr.EnableForceRelocateImages),
                  flag_name(strict_state, strict.RaiseExceptionOnInvalidHandleReference),
                  flag_name(extension_state, extension.DisableExtensionPoints),
                  flag_name(images_state, images.NoRemoteImages && images.NoLowMandatoryLabelImages),
                  flag_name(sehop_state, sehop.EnableSehop),
                  flag_name(redirection_state, redirection.EnforceRedirectionTrust),
                  flag_name(sidechannel_state,
                            sidechannel.SmtBranchTargetIsolation &&
                            sidechannel.SpeculativeStoreBypassDisable),
                  flag_name(cfg_state, cfg.EnableControlFlowGuard),
                  flag_name(shadow_state, shadow.EnableUserShadowStack),
                  flag_name(win32k_state, win32k.DisallowWin32kSystemCalls),
                  flag_name(fonts_state, fonts.DisableNonSystemFonts),
                  flag_name(signature_state, signature.MicrosoftSignedOnly),
                  flag_name(children_state, children.NoChildProcessCreation),
                  flag_name(dynamic_state, dynamic.ProhibitDynamicCode));
    (void)fflush(stream);
}
