# aegis-term

A small C17 terminal emulator project for Linux and FreeBSD, with a pure terminal core and replaceable SDL3 UI boundary.

Current status: early vertical slice. The core, deterministic transcript harness, invariant fuzz harness, sanitizer build, pixman/fcft renderer, SDL3 shell window, and POSIX PTY path exist. This is not yet a complete xterm-compatible terminal.

## Build

```sh
meson setup build
meson compile -C build
meson test -C build --print-errorlogs
```

The GUI requires SDL3, fcft, pixman, FreeType, fontconfig, HarfBuzz, and their development headers. SDL3 is built locally in this development environment with OpenGL/Vulkan and unused subsystems disabled to avoid loading GPU driver stacks for a software-rendered terminal.

## Verification

See `docs/verification.md` for what is and is not verified. See `docs/performance.md` for measurement rules and current baseline.

Core principles: test observable behavior, keep the domain model explicit, verify the real artifact, and make invalid states hard to represent.
