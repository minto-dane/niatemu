# aegis-term

A small C17 terminal emulator project for Linux and FreeBSD, with a pure terminal core and replaceable SDL3 UI boundary.

Current status: active development slice. The core includes alternate screen, scrollback, xterm-style modes, mouse/focus/bracketed-paste protocol state, true color, configurable tab stops, grapheme-cluster storage, East Asian width configuration, and a shaped pixman/fcft renderer. This is not yet a complete xterm-compatible terminal.

## Build

```sh
tools/build-deps.sh
export PKG_CONFIG_PATH="$PWD/.deps/fcft-shaped/lib/x86_64-linux-gnu/pkgconfig:$PWD/.deps/sdl3-nogl/lib/pkgconfig:$PKG_CONFIG_PATH"
meson setup build
meson compile -C build
meson test -C build --print-errorlogs
```

Linux builds enable a seccomp sandbox before untrusted terminal input is accepted. For low-level debugging only, `AEGIS_DISABLE_SANDBOX=1` disables that protection. See `docs/security.md` for scope and limits.

The GUI requires SDL3, fcft 3.1 or newer, pixman, FreeType, fontconfig, HarfBuzz, utf8proc, and their development headers. `tools/build-deps.sh` builds SDL3 without GPU driver stacks and fcft with grapheme/text-run shaping enabled. For running the locally built GUI, include `.deps/fcft-shaped/lib/x86_64-linux-gnu` and `.deps/sdl3-nogl/lib` in `LD_LIBRARY_PATH`.

## Verification

See `docs/verification.md` for what is and is not verified. See `docs/performance.md` for measurement rules and current baseline.

Core principles: test observable behavior, keep the domain model explicit, verify the real artifact, and make invalid states hard to represent.
