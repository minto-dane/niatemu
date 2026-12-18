#ifndef NIATEMU_MITIGATIONS_WINDOWS_H
#define NIATEMU_MITIGATIONS_WINDOWS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

/* Which process is being hardened. The profiles differ in what is safe to
   forbid: the ui renders text and talks to the desktop, while the parser and
   image decoder are headless data processors that must be able to do almost
   nothing. */
typedef enum WindowsSecurityProfile {
    WINDOWS_SECURITY_UI = 0,
    WINDOWS_SECURITY_PARSER,
    WINDOWS_SECURITY_IMAGE_DECODER,
} WindowsSecurityProfile;

/* Applies every process mitigation policy that is meaningful for the
   profile. Policies the running Windows version or the binary itself cannot
   support are skipped when they are optional; a policy the profile requires
   that cannot be enabled fails the call with a description in reason.
   Call once, as early as the profile allows (the ui must finish loading its
   libraries first; helpers can call it immediately). */
bool windows_apply_mitigations(WindowsSecurityProfile profile,
                               char *reason, size_t reason_size);

/* Prints the effective policy state as one "key=value" line. Used by the CI
   test and by the release verification inside the AppContainer. */
void windows_report_mitigations(FILE *stream);

#endif
