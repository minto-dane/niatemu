# Verification policy and current status

A pass is scoped evidence, never a claim that the whole application is bug-free.

## Current executable checks

```sh
meson test -C build --print-errorlogs
./build/fuzz-core < input
./build/bench-core 20000
```

A sanitizer build is created with:

```sh
meson setup build-sanitize -Db_sanitize=address,undefined -Db_lundef=false
meson compile -C build-sanitize
meson test -C build-sanitize --print-errorlogs
```

## What is currently verified

- The core behavior tests exercise public terminal behavior: printable text, newline and carriage return, CSI cursor movement, erasing, SGR attributes, scrollback order, wide UTF-8 scalar cells, invalid UTF-8 replacement, device-attribute responses, resize clamping, and wide-cell invariants.
- `fuzz-core` consumes arbitrary bytes and checks terminal invariants after input and repeated resizes.
- ASan/UBSan builds run the same behavior tests.
- The GUI executable has been run on Linux/X11 with `/bin/sh`: typed input reached the shell, output rendered, colors rendered, and the cursor was visible.

## What is not yet verified

- Full VT100/xterm compatibility.
- Grapheme clusters, ZWJ emoji sequences, shaping across complex scripts, and terminal-wide Unicode conformance.
- Alternate screen, mouse reporting, bracketed paste, focus events, clipboard, scrollback UI, selection, tabs, and IME.
- Wayland runtime behavior.
- FreeBSD build and runtime behavior.
- Formal verification. The intended targets are parser state transitions, grid/scrollback invariants, resize behavior, and lifecycle ordering.
- Performance assertions in CI. Current benchmark output is diagnostic only.

## Test quality rules

- Tests assert user-visible state through `term.h` or external process behavior.
- Tests must not assert private helper call order or implementation details.
- A regression test must fail on the broken revision when practical.
- Coverage is evidence about what was exercised, not proof of correctness. Mutation testing and formal checks are planned because line coverage alone is weak evidence.

Renderer smoke coverage is intentionally behavioral rather than pixel-hash based: it verifies that the real pixman/fcft pipeline changes output pixels for grapheme and preedit rendering without depending on a specific system font version. Exact glyph shape/font fallback remains environment-dependent and is not treated as a formally verified property.

## Sandbox verification

The Meson test `sandbox blocks new filesystem access` runs a separate executable that enters the same production seccomp filter used by the GUI, then attempts filesystem open and `execve`. The test is meaningful only because the violation process exits nonzero after printing proof that the sandbox was entered; it does not pass merely because the executable crashed for an unrelated reason. Live GUI smoke evidence also checked `/proc/<pid>/status` for `Seccomp: 2` while input, Unicode rendering, and resize continued to work.
