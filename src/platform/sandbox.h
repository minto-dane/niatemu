#ifndef NIATEMU_SANDBOX_H
#define NIATEMU_SANDBOX_H

#include <stdbool.h>

typedef enum SandboxResult {
    SANDBOX_ENABLED = 0,
    SANDBOX_UNSUPPORTED,
    SANDBOX_FAILED,
    SANDBOX_DISABLED,
} SandboxResult;

SandboxResult platform_sandbox_enter(void);
const char *platform_sandbox_result_name(SandboxResult result);

#endif
