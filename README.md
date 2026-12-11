# niatemu

A small C17 terminal emulator project for Linux and FreeBSD, with a pure terminal core and replaceable SDL3 UI boundary.

Current status: active development slice. The core includes alternate screen, scrollback, xterm-style modes, modifyOtherKeys/XTFMTKEYS key encoding, mouse/focus/bracketed-paste protocol state, true color, configurable tab stops, grapheme-cluster storage, East Asian width configuration, bounded OSC 8 hyperlink metadata, and a shaped pixman/fcft renderer. The UI supports configuration-file theme/font settings, visual bell, scrollback search/selection/clipboard, IME preedit display, and confirmed ctrl-click hyperlinks. This is not yet a complete xterm-compatible terminal.

## Screenshots

| | |
|---|---|
| ![terminal with truecolor output and CJK text](docs/screenshots/basic.png) | ![split panes](docs/screenshots/split-panes.png) |
| ![Japanese UI menu](docs/screenshots/menu-japanese.png) | ![settings overlay](docs/screenshots/settings.png) |

The UI localizes to Japanese automatically under a `ja` locale.

## Install

```sh
./install.sh
```

This installs distribution build dependencies (apt/dnf/pacman), builds the
vendored SDL3/fcft once into `.deps/`, compiles a release binary, and
installs everything into `~/.local`: the binary with its bundled libraries,
the application icon, and the desktop entry — so niatemu appears in your
application launcher. No root is needed for the install itself. Verified on
Debian 13 and Ubuntu 22.04+; set `NIATEMU_PREFIX` to change the install
location, `NIATEMU_SKIP_DEPS=1` to skip the dependency installer.

## Build manually

```sh
tools/build-deps.sh
export PKG_CONFIG_PATH="$PWD/.deps/fcft-shaped/lib/x86_64-linux-gnu/pkgconfig:$PWD/.deps/sdl3/lib/pkgconfig:$PKG_CONFIG_PATH"
meson setup build
meson compile -C build
meson test -C build --print-errorlogs
```

Build dependencies on Debian/Ubuntu: `clang cmake meson ninja-build
pkg-config wget libfreetype-dev libfontconfig-dev libpixman-1-dev
libharfbuzz-dev libutf8proc-dev libx11-dev libxext-dev libxcursor-dev
libxi-dev libxrandr-dev libxss-dev libxkbcommon-dev libwayland-dev
libegl1-mesa-dev libibus-1.0-dev libdbus-1-dev`.

Linux builds enable a seccomp sandbox before untrusted terminal input is accepted. For low-level debugging only, `NIATEMU_DISABLE_SANDBOX=1` disables that protection. See `docs/security.md` for scope and limits.

The GUI requires SDL3, fcft 3.1 or newer, pixman, FreeType, fontconfig, HarfBuzz, utf8proc, and their development headers. `tools/build-deps.sh` builds SDL3 and fcft with grapheme/text-run shaping enabled. It applies the local `patches/fcft-memory-face-loader.patch` so sandboxed runtime font zoom can instantiate fonts through memory-mapped descriptors supplied by the font broker; the patch is local packaging infrastructure, not an upstream contribution. Presentation prefers SDL's software renderer everywhere — XShm on X11 and, on Wayland, the wl_shm window framebuffer supplied by the local `patches/sdl-wayland-shm-framebuffer.patch` (SDL3 upstream only supports EGL presentation there, which would drag in the whole GL stack — llvmpipe cost ~38MB private memory on GPU-less systems). The software path presents at identical memory cost on X11 and Wayland (~22MB total RSS, ~10MB private dirty), falling back to GL only when the shm path is unavailable. For running the locally built GUI, include `.deps/fcft-shaped/lib/x86_64-linux-gnu` and `.deps/sdl3/lib` in `LD_LIBRARY_PATH`.

## Configuration

The GUI reads a strict key/value file from `$XDG_CONFIG_HOME/niatemu/config.ini` or `~/.config/niatemu/config.ini`; set `NIATEMU_CONFIG` to choose an explicit path. Unknown keys are ignored, but malformed known keys reject the whole file atomically and retain defaults.

```ini
font_size=12
foreground=#dddddd
background=#000000
color1=#cc0000
scrollback_lines=1000
bell=visual
```

Hyperlinks are accepted only for bounded `http://` and `https://` OSC 8 URIs. They are never opened automatically: ctrl-click shows the URI and requires an explicit `y`; `n` or Escape cancels. Process launching is delegated to a tiny pre-sandbox broker that revalidates the URI and invokes `xdg-open` without shell interpolation, so the sandboxed UI itself never gains `execve` capability.

## Verification

See `docs/verification.md` for what is and is not verified. See `docs/performance.md` for measurement rules and current baseline.

Core principles: test observable behavior, keep the domain model explicit, verify the real artifact, and make invalid states hard to represent.
