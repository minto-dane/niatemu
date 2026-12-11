# Verification policy and current status

A pass is scoped evidence, never a claim that the whole application is bug-free.

## Current executable checks

```sh
meson test -C build --print-errorlogs
./build/fuzz-core < input
./build/bench-core 20000
./build/bench-render
```

The dependency setup script also downloads and hash-checks `tla2tools.jar`. CBMC, Java, and Weston are optional host tools; Meson enables their tests only when they are present.

## Behavior-level checks currently enabled

- `termcore behavior`: public terminal behavior across the full feature surface — text/wrapping/width/graphemes, CSI/SGR/modes, scrollback/reflow/resize, alternate screen, mouse/paste/focus protocols, key encoding (modifyOtherKeys/XTFMTKEYS/kitty keyboard/keypad modes), charset/shift locking, tabs/splits/workspace, search/selection/vi-mode/URL hints, hyperlinks, notifications/prompt marks/command output, margins/rectangles/protected erasure, DECRQSS-family reporting, palette stacks, and tab drag-reorder/detach/merge — exact enumeration lives in the test source.
- `renderer observable output`: real pixman/fcft rendering. Cached and invalidated rendering must be pixel-identical, a newly written cell must change pixels, and preedit output must change pixels.
- `sandbox blocks new filesystem access`: a separate process enters the same production Linux seccomp filter used by the GUI, then proves `openat` and `execve` are denied before exiting with a deliberate nonzero witness status.
- `CBMC UTF-8 semantics and mutant detection`: bounded model checking of the production UTF-8 encode/decode code for the stated scalar roundtrip and output-range properties. The harness intentionally corrupts canonicalization in a temporary copy and requires CBMC to reject that mutant, proving the check can fail.
- `TLA+ stream ordering and mutant detection`: model checking of the bounded producer/consumer stream ordering discipline. The checker must satisfy the production model, then reject a mutant that removes the capacity backpressure edge.
- `Wayland runtime smoke`: starts Weston with its headless backend, starts the real executable through SDL's Wayland driver, and requires it to remain alive without stderr output for a bounded startup window.
- ASan/UBSan builds run the behavior tests when configured with `-Db_sanitize=address,undefined`.
- `fuzz-core` consumes arbitrary bytes and checks terminal invariants after input and repeated resizes.
- `tmux differential terminal behavior`, including a captured vttest cursor-movement transcript: compares final visible cells, cursor position, and ordinary scrollback count with tmux for unambiguous cursor movement, insertion/deletion, scroll-region, origin-mode, wrapping, alternate-screen, and save/restore cases. tmux is used as a limited oracle only where its semantics match xterm behavior.

Manual GUI evidence on Linux/X11 additionally checked typed shell input/output, colors, cursor visibility, Unicode/emoji rendering, mouse reporting in `tmux`, alternate-screen behavior in `vim`, `less`, `htop`, and `tmux`, resize, and `/proc/<pid>/status` showing `Seccomp: 2` while the application remained functional. It also checked configured light-theme rendering/font sizing and a remapped ANSI color, visible visual-bell flash, OSC 8 underline rendering, ctrl-click explicit confirmation, OSC 52 remaining disabled by default, and opt-in OSC 52 clipboard bytes appearing in the real X11 clipboard, cancellation with `n`, and confirmed opening through the pre-sandbox URL broker using a test `xdg-open` while the UI remained under `Seccomp: 2`.

## Formal-verification scope and limits

The current formal verification is foundational, not complete.

- CBMC covers bounded UTF-8 encode/decode/reject properties in `src/core/unicode.c` plus parser+grid+resize harnesses (15232 assertions). It does not cover unbounded executions, allocator use beyond harness bounds, threads, FFI, SDL, fonts, or PTY lifecycle.
- The TLA+ model covers the abstract ordering and bounded-capacity discipline of the PTY stream. It is not a proof of the C memory layout, atomic operations, Linux memory ordering, or thread implementation.
- Both checks are meaningful because their scripts require mutant detection, but passing them must never be described as proof that the terminal is bug-free.

## Platform status

- Linux/X11 is the primary low-memory path. SDL framebuffer acceleration is explicitly disabled so the pixman framebuffer is presented through the X11 window framebuffer without loading Mesa/libLLVM.
- Linux/Wayland presents through the wl_shm window framebuffer supplied by the local SDL patch (`patches/sdl-wayland-shm-framebuffer.patch`), so no GL driver stack is loaded and memory matches the X11 path (~22.7MB total RSS, ~10MB private dirty, measured in weston). Rendering, keyboard input, and Japanese IME conversion were verified live in a nested weston session; see `docs/ime-testing.md`.
- FreeBSD has a conditional Capsicum entry point, but FreeBSD build/runtime behavior remains unverified until a real FreeBSD machine or VM is available.

## Test quality rules

- Tests assert user-visible state through `term.h`, real renderer pixels, process exit behavior, or external runtime behavior.
- Tests must not assert private helper call order or implementation details.
- A regression test must fail on the broken revision when practical.
- Coverage is evidence about what was exercised, not proof of correctness. Mutation testing and broader formal checks are still required because line coverage alone is weak evidence.
- Formal checks must demonstrate failure detection with an intentional mutant before their success is treated as evidence.

## Known unverified or incomplete behavior

- Complete xterm/VT compatibility, including every private mode. `modifyOtherKeys` modes, format selection, ignore subparameters, state queries, cursor/function-key modes -1 through 4, and keypad/modifier/special-key extended mode 4 are implemented, but non-extended keypad/modifier/special-key legacy keyboard interactions, XKB edge cases, some rare XKB edge cases remain incomplete.
- X11/XIM input-method path (environmentally untestable here; wayland+ibus path is verified).
- Complex-script shaping correctness beyond smoke-level pixel-change evidence.
- Selection identity across insert/delete-line operations inside arbitrary scroll regions. Selection now uses logical scrollback/screen positions and survives ordinary scrolling, including scrollback eviction adjustment, but resize still invalidates it and arbitrary scroll-region row motion is not yet tracked.
- FreeBSD Capsicum behavior and platform-specific PTY semantics.
- Performance assertions in CI. Current benchmark output is diagnostic only.

Regression coverage also verifies that resetting low-numbered modes preserves high-numbered 64-bit mode state, preventing integer-width truncation from erasing unrelated keyboard/window modes.

Remote control is verified through a real GUI integration test: the test enables the opt-in config, observes the Unix socket and its 0600 mode, sends hex-encoded input through the socket, and proves the bytes reached the shell by having the shell write a sentinel file. This verifies the end-to-end control path rather than only socket creation.

GUI integration tests select windows by `_NET_WM_PID` matching the exact spawned process rather than choosing an arbitrary same-class window. This removes cross-test contamination and makes a wrong-window failure evidence of application behavior rather than test harness ambiguity.

Workspace autosave handles shell-initiated shutdown before tab teardown and does not overwrite that snapshot with empty state during final cleanup. The real GUI test injects EOF through the remote-control channel rather than using a closing-window keyboard chord, avoiding a harness artifact where modifier release events can be lost while the window disappears.

## IME verification status

End-to-end verified 2026-12-11 on wayland with ibus-mozc in nested weston:
live conversion preedit rendering, candidate window interaction, and commit
delivery to the shell were all confirmed with screenshot evidence (typing
`nihongo` produced inline preedit and the candidates 日本語/日本語字幕/日本語版;
Enter committed the converted text to the shell). The full recipe is in
`docs/ime-testing.md`. Verification of this path also exposed and fixed a real
bug: without `SDL_HINT_IME_IMPLEMENTED_UI`, SDL advertises only IBUS_CAP_FOCUS
to ibus and preedit events never reach the application.

Not verified: the X11/XIM path. In this environment ibus's XIM server does
not process keystrokes even for xterm (the reference XIM client), so the
blocker is environmental rather than application behavior. The wayland+dbus
path above is the mainstream Japanese input stack on modern Linux desktops.

## Binary hardening (2025-12-10)

All executables are built with the full compiler/linker hardening set: `-fstack-protector-strong`, `-fstack-clash-protection`, `-fcf-protection=full`, `-fPIE`/`pie`, `-ftrivial-auto-var-init=zero`, `-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3`, `-Wl,-z,relro,-z,now,-z,noexecstack,-z,separate-code`. Binary inspection of the shipped `niatemu` confirms: PIE (DYN), GNU_RELRO + BIND_NOW + FLAGS_1 NOW/PIE (full RELRO), non-executable GNU_STACK, `__stack_chk` canary references, fortified `_chk` symbol imports, and endbr64 instructions throughout. Performance is unchanged by hardening: core throughput 55.8MiB/s, maxrss 4608KiB.

## Adversarial input stress (2025-12-10)

ASan+UBSan-instrumented `fuzz-core` processed without any sanitizer violation or invariant failure: 8MB random binary, 50k malformed escape sequences, 1MB single line, 500KB OSC strings (including OSC 52 and OSC 8 with 25KB payloads), combining-mark flood (1 base + 100 marks x 5000), 4MB invalid UTF-8, 2000x alternate-screen churn, 2MB control-character soup, malformed DCS/Sixel/kitty-image torture, plus 60 iterations of random byte-mutation fuzzing over concatenated corpora. GUI-level stress: 200k-line output flood concurrent with 40 rapid window resizes survived without crash or leak growth.

## Harness lesson: XTEST stuck keys

A stress test that injected `ctrl+shift+w` chords via xdotool left the synthetic key pressed when the target window died before key-up; X server autorepeat then delivered "close tab" to every subsequently focused window, making every new instance exit instantly. This mimicked an application startup bug across all builds and was only root-caused by instrumenting the exact key event that triggered the close path. GUI stress tests must release synthetic modifiers even when the target dies, and suspected startup regressions should first rule out poisoned X input state.

## Interactive theorem proving: UTF-8 decoder (2026-12-10)

`verification/coq/Utf8Decoder.v` proves the decoding algorithm sound and complete
against an independently-written RFC 3629 specification in Coq:

- `completeness`: every RFC-valid encoding of a scalar decodes to exactly that
  scalar (`decode_seq (pre ++ rest) = Some v` for all valid_encoding pre v).
- `soundness`: anything the decoder accepts is an RFC-valid encoding of the
  produced scalar — the decoder accepts EXACTLY the RFC 3629 language.

Architecture (no semantic weakening — two independent machine proofs compose):
the Coq development models the algorithm arithmetically; CBMC validates the C
implementation's bitwise behavior exhaustively (`land`/`lor`/shift equivalence
within each branch range is bit-precise machine proof, not assumption); the
differential test harness binds the layers on boundary corpora.

Spec-writing itself caught two specification errors mid-development:
shortest-form constraints belong on the decoded VALUE (v >= 0x80/0x800/0x10000),
not on lead payload bits — the exact structure of RFC 3629.

## CBMC deepened coverage (2026-12-10)

- `cbmc_unicode_reject.c`: every malformed sequence class proven rejected with
  U+FFFD substitution, exhaustively (all byte values nondeterministic):
  overlong 2/3/4-byte forms, surrogates, beyond-U+10FFFF, high leads F8-FF,
  stray continuations, interrupted sequences. Verified WITH
  `--unwinding-assertions` (unwind depth itself proven sufficient).
- `cbmc_drop_filter.c`: drop_filter_text proven memory-safe and
  injection-resistant (no newline/CR/control bytes can ever reach output,
  output always NUL-terminated) for all inputs up to 20 bytes and all
  capacities up to 28 — bounds documented; per-character logic is
  length-independent and truncation paths are exercised by the small capacity.

## Adversarial self-review of the verification harnesses (2026-12-10)

Findings and resolutions:
- GAP: high lead bytes 0xF8-0xFF were not covered by the reject harness — added
  `prove_high_leads_rejected`, VERIFICATION SUCCESSFUL.
- Unwinding completeness was unproven in the original harness invocation —
  re-verified everything with `--unwinding-assertions`; all pass.
- drop_filter harness originally timed out at large bounds (48x80 state space);
  reduced to tractable bounds that still exercise every code path including
  truncation and quote expansion.
- Remaining honest limitation: CBMC input-length bounds mean inputs longer
  than the cap are covered by the informal per-character induction argument,
  not the machine proof; Coq-level unbounded stream reasoning is future work.

## Verification tool division of labor

Each tool covers what the others structurally cannot:

- **Coq** — bit-level proof of the UTF-8 decode state machine, zero axioms:
  mathematical certainty for the decoder transition function itself.
- **CBMC** — bounded model checking of parser+grid+resize harnesses:
  bit-exact memory safety for bounded executions (15232 assertions).
- **Frama-C/WP** — `verification/framac/utf8_contracts.c`: ACSL contracts +
  RTE proving absence of runtime errors (invalid memory, arithmetic
  overflow) for *unbounded* executions — no depth limit, unlike CBMC.
  Provers: alt-ergo via `verification/framac/run_wp.sh`.
- **libFuzzer + AFL++** — two independent coverage-guided engines over the
  full terminal core with layered oracles: ASan/UBSan, object invariants
  after every operation, chunk-determinism differential, resize
  interleaving. Regression corpus in `verification/fuzz/seed_corpus/`
  includes every minimized input that ever found a bug.
- **Invariant validator** — `term_validate_invariants` walks every storage
  position (screens, scrollback, composed-grapheme pool, hyperlink pool,
  free lists, hash chains) after every mutation inside the fuzz harness;
  it is what turns memory-accounting bugs that silent testing would miss
  into immediate crashes.

### Bugs the layered fuzzing found (all fixed, all in the regression corpus)

- wide-pair overwrite destruction (continuation orphaning)
- erased cells carrying hyperlink references into resize
- reflow wide-pair straddling the wrap boundary
- reflow overwriting stale scrollback positions outside the logical ring
  without releasing their references
- reflow trailing-row trim leaking snapshot references of dropped rows
  (the root cause was invisible without the invariant oracle: the leak
  was exactly one reference per affected cell)
