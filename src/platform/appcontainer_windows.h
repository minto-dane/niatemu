#ifndef NIATEMU_APPCONTAINER_WINDOWS_H
#define NIATEMU_APPCONTAINER_WINDOWS_H

#include <windows.h>

#include <stdbool.h>
#include <stddef.h>

/* A named AppContainer profile: the Windows sandbox identity for the ui,
   parser and decoder processes. A Less Privileged AppContainer gets no
   capabilities beyond "all application packages" (system DLL access) -
   no network, no user files, no devices - and can only reach resources
   whose ACLs name its SID. */
typedef struct WindowsAppContainer WindowsAppContainer;

/* Creates the profile if needed (same name reuses it), requesting the
   less-privileged variant. Returns NULL when the profile cannot be
   created. */
WindowsAppContainer *windows_appcontainer_open(const char *name, bool less_privileged);
/* Deletes the profile and releases it. All processes in the container
   must have exited first. */
void windows_appcontainer_close(WindowsAppContainer *container);

/* Security capabilities for CreateProcess (PROC_THREAD_ATTRIBUTE_SECURITY_
   CAPABILITIES). Owned by the container, valid until close. */
const SECURITY_CAPABILITIES *windows_appcontainer_capabilities(const WindowsAppContainer *container);

/* "S-1-15-2-..." for logs and diagnostics. */
const char *windows_appcontainer_sid_string(const WindowsAppContainer *container);

#endif
