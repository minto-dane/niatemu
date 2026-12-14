# Verification

How niatemu is verified, what each layer covers, and — just as important —
what it does not cover. A passing check is scoped evidence, never a claim
that the application is bug-free.

## Running the checks

```sh
meson test -C build --print-errorlogs
./build/fuzz-core < input
./build/bench-core 20000
./build/bench-render
```

CBMC, Java (TLA+), tmux, and Weston are optional host tools; Meson enables
their tests only when they are installed. CI installs CBMC, a JDK, and tmux
so the proof-level checks run on every push rather than silently skipping.

## The verification layers

Each tool covers what the others structurally cannot.

- **Coq** — `verification/coq/Utf8Decoder.v` proves the UTF-8 decoding
  algorithm sound and complete against an independently written RFC 3629
  specification: every valid encoding of a scalar decodes to exactly that
  scalar (completeness), and anything the decoder accepts is a valid
  encoding of the produced scalar (soundness). Zero axioms.
- **CBMC** — bounded model checking of the production C: UTF-8 encode/
  decode/reject exhaustively over malformed-input classes (overlong forms,
  surrogates, beyond-U+10FFFF, high leads, stray continuations), plus
  parser, grid, and resize harnesses — bit-exact memory safety for bounded
  executions with `--unwinding-assertions`. Honest limitation: inputs
  longer than the harness bounds are covered by per-character induction
  arguments, not machine proof.
- **TLA+** — model checking of the bounded producer/consumer stream
  ordering discipline of the PTY path. Abstract model only: not a proof of
  C memory layout or thread implementation.
- **Frama-C/WP** — ACSL contracts proving absence of runtime errors for
  unbounded executions where CBMC depth limits apply.
- **libFuzzer + AFL++** — two independent coverage-guided engines over the
  full terminal core with layered oracles: ASan/UBSan, object invariants
  after every operation, chunk-determinism differentials, resize
  interleaving. `term_validate_invariants` walks every storage position
  after every mutation; it is what turns memory-accounting bugs that
  silent testing would miss into immediate crashes.
- **MSan harnesses** (CI: `security.yml`) — MemorySanitizer covers the
  one class ASan cannot: reads of uninitialized memory. The gui binary
  cannot be instrumented without rebuilding its entire shared-library
  closure, but the terminal core — the code hostile input actually
  reaches — links only the in-tree utf8proc, so the core test harnesses
  run fully instrumented on every push. `-ftrivial-auto-var-init=zero`
  already removes most automatic-variable instances structurally; MSan
  covers the heap remainder. Fuzzing is not part of CI by maintainer
  decision — campaigns run locally (`verification/fuzz/`) where hours of
  fuzz time do not burn shared runner minutes.
- **TSan build check** — ThreadSanitizer is kept compilable but has no
  runtime test, deliberately: the concurrency architecture is
  multi-process with explicit shared-memory protocols, the ui process is
  seccomp-confined without clone/fork (tsan's runtime threads cannot
  even start), and tsan cannot model cross-process lock-free protocols —
  a false-positive oracle would be worse than no test.
- **tmux differential** — final visible cells, cursor position, and
  scrollback counts compared with tmux for unambiguous cursor movement,
  insertion/deletion, scroll-region, origin-mode, wrapping, alternate
  screen, and save/restore cases. tmux is used as a limited oracle only
  where its semantics match xterm.
- **seccomp proof test** — a separate process enters the production Linux
  seccomp filter and proves `openat`/`execve` are denied before exiting
  with a deliberate witness status.
- **real-GUI integration tests** — drive the actual binary through X11:
  typed input, selection, tab/split/workspace operations, menus, settings,
  font zoom, memory behavior. Tests select windows by `_NET_WM_PID` of the
  exact spawned process, so a wrong window is evidence about the
  application, never harness ambiguity.

Every formal check must demonstrate failure detection with an intentional
mutant before its success is treated as evidence.

## Binary hardening

All executables build with `-fstack-protector-strong`,
`-fstack-clash-protection`, `-fcf-protection=full`, PIE,
`-ftrivial-auto-var-init=zero`, `_FORTIFY_SOURCE=3`, full RELRO,
non-executable stack. Binary inspection of the shipped executable
confirms each property; throughput is measurably unchanged.

## Platform verification status

- **Linux/X11** — primary path. SDL framebuffer acceleration explicitly
  disabled so the pixman framebuffer is presented through the X11 window
  framebuffer without Mesa.
- **Linux/Wayland** — presents through the wl_shm window framebuffer added
  by the local SDL patch; memory at parity with X11. IME verified
  end-to-end with ibus-mozc in nested weston (preedit, candidate window,
  commit); recipe in `docs/ime-testing.md`. Client-side decorations use
  libdecor's cairo plugin; the GTK plugin is deliberately excluded because
  it costs tens of megabytes and performs runtime file IO incompatible
  with the seccomp sandbox.
- **Debian 13 packaging** — the `.deb` and APT repository flow are
  verified by installing and launching inside a clean Debian 13 container
  on every release.
- **FreeBSD** — Capsicum entry point exists but build/runtime behavior is
  unverified until a real FreeBSD machine is available.

## Known unverified or incomplete behavior

- X11/XIM input method path: environmentally untestable here (ibus's XIM
  server does not process keystrokes even for xterm, the reference
  client). The Wayland+dbus path is the mainstream stack on modern
  desktops.
- Complex-script shaping correctness beyond pixel-level smoke evidence.
- Selection identity across insert/delete-line operations inside
  arbitrary scroll regions: selection uses logical positions and survives
  ordinary scrolling and scrollback eviction, but resize invalidates it
  and scroll-region row motion is not yet tracked.
- Legacy (non-extended) keyboard protocol interactions and rare XKB edge
  cases.
- Performance assertions in CI: benchmark output is diagnostic only.

## Writing tests: hard-won rules

- Tests assert user-visible state through `term.h`, real renderer pixels,
  process exit behavior, or external runtime behavior — never private
  helper call order or implementation details.
- A regression test must fail on the broken revision when practical. In
  particular, GUI click tests must compute coordinates from actual
  layout: a click test that hardcodes pixel positions can silently depend
  on a coordinate bug (this has happened).
- Memory tests must account for glibc arena behavior: freed heap stays
  in RSS unless trimmed, appearing as bounded one-time steps at random
  times. Either run the child with `MALLOC_TRIM_THRESHOLD_` or measure
  floors/slopes, never adjacent points.
- Synthetic X input (xdotool) must release modifiers even when the
  target window dies mid-chord, or X autorepeat poisons every subsequent
  test window.
- Coverage is evidence about what was exercised, not proof of
  correctness.
