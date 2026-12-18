# Windows port

Status: the portable terminal core builds and its test suite runs on
Windows (`windows-core` CI job, MSYS2/UCRT64), and the ConPTY pseudo
terminal backend (`src/platform/pty_windows.c`) is implemented and
exercised on the runner (spawn, resize, read, write, exit code, job
teardown). The GUI platform layer, process isolation and packaging are
not ported yet. There is no Windows
developer machine in this project, so every Windows claim is verified by
CI on `windows-latest`.

## Why this is a port, not a flag

The Linux product's security model is built out of Linux primitives. The
Windows build must reach an equivalent posture with Windows primitives,
not by dropping the protections.

| Concern | Linux today | Windows equivalent |
|---|---|---|
| PTY | `posix_openpt` + `forkpty` | ConPTY (`CreatePseudoConsole`, `PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE`) |
| PTY output pump | `poll` on the master fd | overlapped named-pipe reads or a reader thread |
| Parser isolation | forked Fil-C parser + SCM_RIGHTS fd passing | separate process created with `CreateProcess`, handles passed through `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`, control over named pipes |
| UI syscall sandbox | seccomp filter + `PR_SET_NO_NEW_PRIVS` | AppContainer (LPAC) + restricted token |
| Filesystem/network confinement | seccomp (no open/socket after startup) | AppContainer capability SIDs (no `internetClient`, no filesystem capabilities) |
| Exploit mitigations | ASLR, RELRO, PIE, stack protector, CFI (clang), SafeStack where compatible | CFG, high-entropy ASLR, DEP, ACG (Arbitrary Code Guard), CIG (Code Integrity Guard), blocking non-Microsoft DLLs, `SetProcessMitigationPolicy`, Spectre mitigations |
| Process lifetime | process groups, `PR_SET_PDEATHSIG`, fd EOF chains | Job objects (kill-on-close, memory/UI limits) |
| Runtime checks | ASan+UBSan policy (`runtime_checks=maximum`) | clang-cl ASan; no UBSan equivalent on MSVC |
| Compiler | clang-23 | MSVC for release mitigations, clang-cl for ASan (decided by CI evidence, see below) |
| Non-dumpable process | `prctl(PR_SET_DUMPABLE,0)` | not applicable; DACL and PPL are the Windows tools |
| Cross-window tab docking | X11 properties | disabled (no equivalent without a global dock protocol) |

The layered security design, the exact mitigation policies and compiler
flags, and the verification each claim needs are in
[`windows-security.md`](windows-security.md).

The one thing Windows cannot reproduce is the Fil-C parser: Fil-C does
not target Windows. The isolated parser on Windows has to be built from
the same C sources with the strongest available instrumentation
(clang-cl ASan) and run inside an LPAC job with ACG/CIG and no
capabilities. That is a real reduction in memory-safety guarantee
compared to the Linux product and must be documented as such, not
papered over.

## Phases

1. **Portable core on Windows** (done): meson configures on Windows, the
   terminal core and its tests build, and the core test suite runs in CI.
2. **Platform abstraction**: introduce a platform interface for PTY,
   process spawn, descriptor passing and the event pump. The PTY half is
   done (`pty_windows.c`, tested in CI); still missing are
   `process_windows.c`, a named-pipe control channel and the Windows event
   loop integration. First milestone: a non-isolated GUI window running a
   shell through ConPTY.
3. **Security isolation**: AppContainer + restricted token for the UI,
   Job objects for the process tree, mitigation policies (CFG, ACG, CIG,
   extension-point disable, DLL blocklist), parser process with
   ASan-instrumented build, and a Windows-specific threat model update.
4. **Packaging**: signed installer (MSIX or Inno Setup), reproducible
   release artifacts, and a Windows release job next to the Linux one.

## Ground rules

- Client code never runs on the user's real desktop during development
  here: GUI tests run in CI (or in a private Xvfb/VNC-style session) only.
- A Windows target that silently builds with weaker protections is worse
  than no Windows target: the build fails closed on missing mitigations,
  the same way the Linux build refuses to ship without the sanitizer set.
- Every Windows claim must be backed by a CI job or it does not go in the
  documentation.
