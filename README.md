# niatemu

A small C17 terminal emulator project for Linux, with a pure terminal core and replaceable SDL3 UI boundary.

Current status: active development. Escape-sequence parsing runs in a dedicated [Fil-C](https://fil-c.org) memory-safe process (`niatemu-iso` + `niatemu-parser`), so malformed or hostile terminal output is handled by a component where memory corruption is structurally impossible rather than merely detected. The release build additionally stacks every compatible clang sanitizer — AddressSanitizer, the UBSan family, and implicit-conversion checks — in no-recover mode, turning any residual memory error into immediate safe process death instead of exploitable corruption (x86-64 and aarch64; aarch64 uses the same ASan configuration plus PAC/BTI branch protection).

The core includes alternate screen, scrollback, xterm-style modes, modifyOtherKeys/kitty key encoding, mouse/focus/bracketed-paste protocol state, true color, grapheme-cluster storage, East Asian width configuration, bounded OSC 8 hyperlinks, kitty/sixel images, and a shaped pixman/fcft renderer. The UI supports chrome-style tabs (drag to reorder, detach into a new window, merge between windows, reopen-closed-tab history), split panes, scrollback search/selection/clipboard, persistent history and session restore, IME preedit, Japanese localization, and crash-log capture with an in-terminal viewer.

## Screenshots

| | |
|---|---|
| ![terminal with truecolor output and CJK text](docs/screenshots/basic.png) | ![split panes](docs/screenshots/split-panes.png) |
| ![Japanese UI menu](docs/screenshots/menu-japanese.png) | ![settings overlay](docs/screenshots/settings.png) |

The UI localizes to Japanese automatically under a `ja` locale.

## Install

### APT repository — recommended (Debian 13 / Ubuntu 22.04+, amd64 + arm64)

```
curl -fsSL https://minto-dane.github.io/niatemu/niatemu-archive-key.asc | \
  sudo gpg --batch --yes --dearmor -o /usr/share/keyrings/niatemu-archive-keyring.gpg
echo "deb [arch=amd64,arm64 signed-by=/usr/share/keyrings/niatemu-archive-keyring.gpg] https://minto-dane.github.io/niatemu stable main" | \
  sudo tee /etc/apt/sources.list.d/niatemu.list
sudo apt update && sudo apt install niatemu
```

Once set up, `sudo apt update && sudo apt upgrade` picks up every new release —
no manual downloads.

### Direct .deb download

Download `niatemu_*_amd64.deb` (x86-64) or `niatemu_*_arm64.deb` (aarch64) from the
[latest release](https://github.com/minto-dane/niatemu/releases/latest), then
`sudo apt install ./niatemu_*_amd64.deb`.

The deb is self-contained: it bundles the SDL3/fcft/utf8proc shared libraries
and the private Fil-C runtime the memory-safe parser needs, so no other
packages beyond the system font/X11 stack are required.

### Any Linux — from source

```
./install.sh
```

Builds the vendored dependencies once, compiles with the best available
compiler, and installs into `~/.local` (override with `NIATEMU_PREFIX`) with
the application icon and desktop entry — no root required. Set
`NIATEMU_SKIP_DEPS=1` to skip the distro package bootstrap.

## Build manually

```sh
tools/build-deps.sh
# Use the PKG_CONFIG_PATH and LD_LIBRARY_PATH exports printed by build-deps.sh.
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

The GUI requires SDL3, the patched fcft built by `tools/build-deps.sh`, pixman, FreeType, fontconfig, HarfBuzz, utf8proc, and their development headers. Re-run `tools/build-deps.sh` when upgrading from v0.1.37. `patches/fcft-memory-face-loader.patch` lets sandboxed font zoom load fonts from descriptors supplied by the font broker. `patches/fcft-grid-cache.patch` bounds the font caches and checks shaping before reusing individual glyphs.

Presentation prefers SDL's software renderer — XShm on X11 and, on Wayland, the wl_shm window framebuffer supplied by `patches/sdl-wayland-shm-framebuffer.patch`. This avoids loading a GL stack on GPU-less systems. See [performance measurements](docs/performance.md) for timings and memory usage.

On systemd Linux desktops, niatemu registers its process in a dedicated application cgroup (`app.slice/app-niatemu-<pid>.scope`) before spawning helpers or tab shells, so cgroup-aware task managers can report their combined CPU and memory under one application. Flat per-PID process lists still show each process separately; set `NIATEMU_DISABLE_APP_SCOPE=1` to skip registration. See [architecture](docs/architecture.md).

## Configuration

The GUI reads a strict key/value file from `$XDG_CONFIG_HOME/niatemu/config.ini` or `~/.config/niatemu/config.ini`; set `NIATEMU_CONFIG` to choose an explicit path. Unknown keys and malformed values both reject the whole file atomically, retaining defaults — a mistyped key never silently degrades the configuration.

```ini
font_size=14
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
