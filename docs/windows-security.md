# Windows security design

This document is the security analysis for the Windows port. It records
what Windows provides, how each Linux protection maps onto it, and what
must be verified in CI before any claim goes into the release notes.
Status today: the portable terminal core builds and tests on Windows
(see `windows-port.md`), the ConPTY pseudo terminal backend runs on the
runner, the process mitigation policies are applied and asserted by
`src/platform/mitigations_windows.c` + its CI test, and
`src/platform/appcontainer_windows.c` creates the less-privileged
AppContainer whose CI test proves a user-only file is unreadable from
inside it. Job objects for the full process tree and the isolated parser
are still design.

Baseline: Windows 11. Windows 10 reached end of support in October 2025,
and several of the mitigations below (CET shadow stack, XFG, system-call
filtering) are Windows 11 features. The installer will refuse older
systems rather than ship weaker protection silently.

## Defense layers

| Layer | Linux today | Windows plan |
|---|---|---|
| Compiler hardening | `-fstack-protector`, `-D_FORTIFY_SOURCE=3`, CFI (clang), SafeStack when compatible | `/GS`, `/sdl`, `/guard:cf`, `/guard:ehcont`, `/guard:xfg` where supported, `/CETCOMPAT`, `/Qspectre`, `/ZH:SHA_256`, `/DEPENDENTLOADFLAG:0x800`, `/DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT` |
| Runtime policies | seccomp, `PR_SET_NO_NEW_PRIVS`, non-dumpable | `SetProcessMitigationPolicy` (fail closed), AppContainer, job objects, restricted token |
| UI syscall sandbox | seccomp filter (no open/socket after init) | LPAC AppContainer with no capabilities + `ProcessImageLoadPolicy` + `ProcessExtensionPointDisablePolicy` |
| Parser | Fil-C process (memory safe) | separate process: clang-cl ASan build inside LPAC + ACG/CIG + Win32k lockdown + job object |
| Image decode | forked helper with stricter seccomp | separate LPAC process, same mitigations, signed-module-only |
| Process lifetime | process groups, `PR_SET_PDEATHSIG`, fd EOF chains | job objects with `KILL_ON_JOB_CLOSE`, handle-only inheritance, pipe EOF |
| Runtime checks | ASan+UBSan policy | clang-cl ASan (`/fsanitize=address`); MSVC has no UBSan equivalent |

## Runtime mitigation policies

`SetProcessMitigationPolicy` is called at startup, and the process exits
if a required policy cannot be enabled (`ERROR_ACCESS_DENIED` or a
reported `0` flag is fatal; `ERROR_NOT_SUPPORTED` is fatal for required
ones). The current `PROCESS_MITIGATION_POLICY` set (winnt.h, 2026) is:

- `ProcessDEPPolicy`, `ProcessASLRPolicy` (bottom-up, force relocate,
  high entropy, disallow stripped images)
- `ProcessDynamicCodePolicy` (ACG: no dynamic code after startup)
- `ProcessStrictHandleCheckPolicy` (invalid handle use is fatal)
- `ProcessSystemCallDisablePolicy` (Win32k lockdown for headless processes)
- `ProcessSystemCallFilterPolicy` (Windows 11 system-call filtering)
- `ProcessExtensionPointDisablePolicy` (no AppInit/IME/explorer hooks)
- `ProcessControlFlowGuardPolicy` (CFG plus export suppression and
  strict mode)
- `ProcessSignaturePolicy` (CIG: Microsoft-signed modules only)
- `ProcessPayloadRestrictionPolicy` (module signature/hash allowlist)
- `ProcessFontDisablePolicy` (no non-system fonts for helper processes)
- `ProcessImageLoadPolicy` (no remote images, no low-integrity images,
  prefer System32)
- `ProcessChildProcessPolicy` (no child processes)
- `ProcessSideChannelIsolationPolicy` (Spectre mitigations: export and
  import address filters, ROP stack pivot/caller checks)
- `ProcessUserShadowStackPolicy` (CET hardware-enforced stack
  protection, strict mode once every loaded module is CET-compatible)
- `ProcessRedirectionTrustPolicy` (RedirectionGuard: no junction/hardlink
  redirections out of the install directory)
- `ProcessUserPointerAuthPolicy` (ARM64 pointer authentication)
- `ProcessSEHOPPolicy`, `ProcessActivationContextTrustPolicy`

ACG (dynamic code) and CET (shadow stack) can only be enabled once
startup has finished allocating executable memory and every loaded
module is CET-compatible; both will be enabled late, in a best-effort
order, and their actual state reported by the security self-test. ASan
and CET shadow stack may conflict; the checked build measures this and
the policy is decided from the result, never assumed.

## AppContainer and process isolation

The UI runs in a Less Privileged AppContainer (LPAC): no capabilities at
all - no `internetClient`, no filesystem capabilities. It can read its
own installation, its own config directory, and the named pipes it shares
with the parser; everything else (user files, network, clipboard,
registry hives, other processes' windows) is denied by the container SID
checks. The window station and desktop are the container's own, so
window-message attacks against the user's desktop do not apply.

The parser and image decoder run in their own LPACs, each with a
restricted token (Administrators and other powerful groups deny-only),
low integrity, and a job object that:

- sets `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` (the whole tree dies when the
  UI's handle closes, even on forced termination),
- caps process memory and active process count (DoS bounds),
- sets `JOB_OBJECT_UILIMIT_*` to deny desktop, clipboard and global atom
  access to headless helpers,
- optionally `JOB_OBJECT_SECURITY_NO_ADMIN`/`RESTRICTED_TOKEN`.

Every `CreateProcess` passes `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` so only
the intended pipe/section handles are inherited - the Windows equivalent
of the explicit fd passing the Linux design already uses. No process
inherits by default.

Named pipes are created with a DACL that grants exactly the participating
AppContainer package SIDs, `PIPE_REJECT_REMOTE_CLIENTS`, and a random
name; shared memory sections get the same treatment.

## The parser, honestly

Fil-C does not target Windows, so the Windows parser is the same C code
compiled with clang-cl ASan and contained by LPAC/ACG/CIG/job objects.
That is a real difference from the Linux product: on Linux the parser is
memory-safe by construction, on Windows it is only detected-after-the-
fact plus contained. The threat-model document must say so. The UI never
parses untrusted bytes itself in either case.

Shell ownership: on Linux the parser is the shell's parent. On Windows
ConPTY is owned by the process that creates the pseudoconsole, and the
shell must not inherit the parser's sandbox token. The two candidates
are (a) the session broker creates the shell in a job outside any
container and hands the pseudoconsole pipes to the parser, or (b) the
parser creates the shell with an explicit unsandboxed token via the
broker. This is an open design question and will be decided by the
phase-2 implementation, with the requirement that the UI and parser
processes never hold a handle that lets them write into the user's other
processes.

## ConPTY

The pseudo terminal backend (`src/platform/pty_windows.c`) already runs on
the Windows runner, and building it surfaced one fact worth recording:

- Standard handles are inherited even with `bInheritHandles = FALSE`. A
  shell created without `STARTF_USESTDHANDLES` would get whatever the UI
  had as stdout/stderr - in the installed product the launcher points
  stderr at the crash log - and its output would bypass the terminal
  entirely. The backend passes null standard handles, which the console
  host replaces with the pseudoconsole's own handles.
- The shell is created suspended, placed in a kill-on-close job and only
  then resumed, so it cannot spawn a grandchild outside the job.
- Closing the console ends the output stream for the reader; teardown
  terminates the job first, because `ClosePseudoConsole` waits for its
  client to exit and would deadlock against a shell blocked on a full
  output pipe.

## Compiler choice

The project's Linux builds use clang-23. For Windows:

- **clang-cl** (LLVM 23, MSVC ABI): same frontend and diagnostics as the
  audited Linux builds, ASan support, `/guard:cf`, `/guard:ehcont`,
  `/CETCOMPAT` support depending on version. Preferred for the checked
  (ASan) build and for source parity.
- **MSVC (cl.exe)**: Microsoft's reference implementation of every
  mitigation flag (`/guard:cf`, `/guard:ehcont`, `/guard:xfg`,
  `/CETCOMPAT`, `/Qspectre`, `/sdl`, `/fsanitize=address`), complete
  Windows SDK support. Required when a mitigation (XFG in particular)
  is only available there.

Decision: the release build uses MSVC for the mitigation flags it alone
supports, the checked build uses clang-cl ASan; both are CI jobs, and the
linker configuration of every shipped binary is asserted with
`dumpbin /headers /loadconfig` (Guard flags, CET marker, EHCONT table,
high-entropy ASLR) before release. A single compiler wins if it covers
the whole matrix, but that is decided by the CI evidence, not by
preference.

## Verification requirements

A claim about Windows hardening is only accepted when a CI job shows it:

1. `niatemu --security-report` prints the effective state of every
   mitigation (`GetProcessMitigationPolicy`) and exits non-zero when a
   required one is off. The release job runs it inside the AppContainer.
   The report itself already exists (`windows_report_mitigations`) and the
   Windows CI job asserts the required set (DEP, high-entropy ASLR with
   forced relocation, strict handle checks, extension-point disable, image
   load restriction, Win32k lockdown for helpers) through
   `GetProcessMitigationPolicy` after applying the parser profile.
2. `dumpbin /headers /loadconfig` assertions on the shipped exe and DLLs.
3. Sandbox probes inside the container attempt file writes outside the
   allowed directories, network connects, clipboard access and process
   creation; all must fail with the documented error.
4. ASan runs the core and parser test suites on Windows.
5. A job-object test kills the UI with `TerminateProcess` and asserts no
   process from the tree survives (the Windows counterpart of
   `tests/gui_process_cleanup.py`).

## Beyond the documented policy API

"Is there anything else - private mitigations that are not in the stable
API but usable in theory?" The investigation's findings:

- The documented `PROCESS_MITIGATION_POLICY` enum *is* the kernel
  interface. `SetProcessMitigationPolicy` validates the policy class and
  the option bits, and the native `NtSetInformationProcess(
  ProcessMitigationPolicy)` takes the same enum. The CI test probes an
  out-of-range class and gets `ERROR_INVALID_PARAMETER`: there is no
  open-ended "enable anything" channel, and reserved bits inside the
  structs are rejected rather than silently honored.
- What exists outside that API and is still usable by a third-party app:

| mechanism | what it adds | availability |
|---|---|---|
| `PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY` at `CreateProcess` | child gets mitigations atomically at creation, no unprotected window | documented, Win10 1709+ |
| IFEO `MitigationOptions` registry (what the Exploit Protection UI writes) | per-exe policy before `main()` runs | needs admin; the installer may set it; same bits as the API |
| PE load config (`/guard:cf`, `/guard:ehcont`, `/guard:xfg`, `/CETCOMPAT`, `/guard:signret`) | CFG, XFG, EHCONT, CET shadow stack, ARM64 return signing metadata | linker/compiler |
| Manifest `<heapType>SegmentHeap</heapType>` | segment heap: metadata protections and randomized layout | documented, Win10 1809+ |
| `SetDefaultDllDirectories`, `HeapSetInformation` termination-on-corruption, `SetErrorMode` | DLL planting, heap corruption is fatal, no error dialogs | implemented in this port |
| Job object security limits, restricted token, integrity level, alternate desktop/window station | sandbox | documented |
| Win32 app isolation (Microsoft) | AppContainer-based isolation for legacy Win32 apps | documented, Win11 24H2+ |
| Protected Process Light | other processes, even administrators, cannot open or inject | requires a Microsoft-issued PPL certificate; not available to this project |
| HVCI, Smart App Control, WDAC | system-wide, not app-level | OS/administrator |

- The genuinely private mitigations are the privileges of Microsoft's own
  signed binaries (PPL, HVCI trust, the hardening of in-box images) and
  whatever the OS applies internally. A third-party application cannot opt
  into them. No evidence was found of a secret, usable mitigation switch;
  the honest position is to enable every documented mechanism, verify it in
  CI, and document the rest as unavailable rather than claim invisible
  protection.
- Deliberately rejected: `RtlSetProcessIsCritical` /
  `ProcessBreakOnTermination` (a killed process would bugcheck the machine
  - a denial-of-service hazard, not a protection).

## Comparison with Windows Terminal

Windows Terminal is Microsoft's reference terminal; niatemu must be
stronger where its architecture allows it and honest where it cannot
be. Microsoft does not publish a complete inventory of the private
mitigations it applies to its own binaries, so this compares what is
public about the architecture, not unverifiable internals:

| property | Windows Terminal | niatemu design |
|---|---|---|
| UI process trust | full trust as the user (desktop app; needs filesystem, clipboard, network for updates) | LPAC AppContainer: no network, no user filesystem, no clipboard; brokers for the few services it needs |
| Escape-sequence parsing | in the UI process (TerminalCore) | separate parser process, confined, never the UI |
| Parser memory safety | C++ in-proc, protected by the UI's mitigations | Linux: Fil-C memory-safe. Windows: ASan-instrumented C in an LPAC job (weaker, documented) |
| Image decoding | in the UI process | separate confined helper process |
| Font parsing | in the UI process (plus system font service) | font broker process outside the sandbox |
| Process tree lifetime | shell is a child of the terminal, ConPTY | job object with kill-on-close around the whole tree |
| Compile-time mitigations | MSVC defaults (CFG, high-entropy ASLR, DEP, GS, SDL checks) | the same plus explicitly asserted load-config checks in CI |
| Runtime policies | standard Microsoft deployment | fail-closed policy application, asserted in CI |

The honest caveat: Microsoft's binaries get OS-level protections that a
third-party signed binary cannot claim (for example HVCI-verified
signing chains and whatever private mitigations the Windows Terminal
team enables). The claim "stronger than Windows Terminal" is therefore
limited to the isolation architecture above, and every row in it must
be demonstrated by a running sandbox test before it is stated as fact.

## Open questions

- Whether ACG and CET shadow stack can be enabled together with ASan in
  the checked build (measure, do not assume).
- Whether the UI can run under CIG (`MicrosoftSignedOnly`) given that
  SDL3 and fcft load only system DLLs when statically linked; if a
  non-Microsoft DLL is required at runtime, CIG stays off and that is
  documented instead of weakened silently.
- IME (TSF) inside an AppContainer, and clipboard access through a broker.
- ConPTY and the shell job ownership model (see above).
- Installer and update signing (MSIX vs Inno Setup, EV certificate,
  SmartScreen reputation), and whether to ship a Windows service for
  updates at all.
