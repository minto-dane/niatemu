#!/bin/sh
# Build a .deb package from a prepared install tree (see install.sh).
# The package installs into /opt/niatemu with /usr/bin/niatemu wrapper,
# hicolor icons and the desktop entry. Debian 13 / Ubuntu 22.04+ compatible.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
VERSION=$(sed -n "s/.*version: '\([0-9.]*\)'.*/\1/p" "$ROOT/meson.build" | head -1)
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT

SRC_PREFIX="${1:-$HOME/.local}"
[ -f "$SRC_PREFIX/lib/niatemu/niatemu-bin" ] || { echo "run ./install.sh first" >&2; exit 1; }

mkdir -p "$STAGE/opt/niatemu" "$STAGE/usr/bin" \
         "$STAGE/usr/share/applications" \
         "$STAGE/usr/share/icons/hicolor/256x256/apps" \
         "$STAGE/DEBIAN"

cp -r "$SRC_PREFIX"/lib/niatemu/* "$STAGE/opt/niatemu/"

# the fil-c parser interpreter was rewritten by install.sh to point inside
# the *install prefix* — but the deb relocates the tree to /opt/niatemu, so
# the interpreter and rpath must be rewritten again for the final location,
# or the parser would only run on the build machine. failure is fatal: a
# deb whose memory-safe parser cannot start silently degrades to nothing.
ARCH=$(dpkg --print-architecture 2>/dev/null || echo amd64)
if [ -f "$STAGE/opt/niatemu/niatemu-parser" ]; then
    # the loader name is arch-specific (ld-fil1-x86_64.so / ld-fil1-aarch64.so)
    # — use whatever install.sh actually bundled rather than hardcoding
    LD_FIL_BASE=$(basename "$(ls "$STAGE"/opt/niatemu/fil-rt/ld-fil1-*.so 2>/dev/null | head -1)" 2>/dev/null)
    if [ -z "$LD_FIL_BASE" ] || [ ! -f "$STAGE/opt/niatemu/fil-rt/$LD_FIL_BASE" ]; then
        echo "error: no fil-c loader in the staged tree — parser would be dead on user machines" >&2
        exit 1
    fi
    patchelf --set-interpreter "/opt/niatemu/fil-rt/$LD_FIL_BASE"              --set-rpath /opt/niatemu/fil-rt              "$STAGE/opt/niatemu/niatemu-parser"
fi
# libdecor loads its GTK plugin by preference when present: the GTK stack
# costs tens of megabytes of RSS and performs runtime file IO that crashes
# under the seccomp sandbox. Point libdecor at a directory containing only
# the cairo plugin (a symlink, resolved against the target system's own
# plugin so ABI always matches) so decorations stay cheap and sandbox-safe.
mkdir -p "$STAGE/opt/niatemu/libdecor-plugins"
MULTIARCH=$(dpkg-architecture -qDEB_HOST_MULTIARCH 2>/dev/null || echo x86_64-linux-gnu)
ln -s /usr/lib/$MULTIARCH/libdecor/plugins-1/libdecor-cairo.so \
    "$STAGE/opt/niatemu/libdecor-plugins/libdecor-cairo.so"
cat > "$STAGE/usr/bin/niatemu" <<'EOF2'
#!/bin/sh
# zero-daemon crash capture — see install.sh for the rationale
NIATEMU_CRASH_DIR="${XDG_STATE_HOME:-$HOME/.local/state}/niatemu/crashes"
mkdir -p "$NIATEMU_CRASH_DIR" 2>/dev/null || true
NIATEMU_TMP_LOG="$NIATEMU_CRASH_DIR/.running-$$.log"
if [ -z "${ASAN_OPTIONS:-}" ]; then
    ASAN_OPTIONS="detect_stack_use_after_return=1:detect_invalid_pointer_pairs=2:strict_string_checks=1:check_initialization_order=true:abort_on_error=1:detect_leaks=0:quarantine_size_mb=16:thread_local_quarantine_size_kb=128"
    export ASAN_OPTIONS
fi
env LD_LIBRARY_PATH="/opt/niatemu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
    LIBDECOR_PLUGIN_DIR=/opt/niatemu/libdecor-plugins \
    /opt/niatemu/niatemu-bin "$@" 2>"$NIATEMU_TMP_LOG"
NIATEMU_RC=$?
if [ -s "$NIATEMU_TMP_LOG" ]; then
    NIATEMU_FINAL="$NIATEMU_CRASH_DIR/crash-$(date +%Y%m%d-%H%M%S)-$$.log"
    mv "$NIATEMU_TMP_LOG" "$NIATEMU_FINAL" 2>/dev/null || true
    cp "$NIATEMU_FINAL" "$NIATEMU_CRASH_DIR/last-crash.log" 2>/dev/null || true
else
    rm -f "$NIATEMU_TMP_LOG"
fi
exit $NIATEMU_RC
EOF2
chmod 755 "$STAGE/usr/bin/niatemu" "$STAGE/opt/niatemu/niatemu-bin"
cp "$SRC_PREFIX/share/icons/hicolor/256x256/apps/niatemu.png" \
   "$STAGE/usr/share/icons/hicolor/256x256/apps/niatemu.png"
sed 's|^Exec=.*|Exec=/usr/bin/niatemu|' "$ROOT/resources/niatemu.desktop" \
    > "$STAGE/usr/share/applications/niatemu.desktop"

INSTALLED_SIZE=$(du -sk "$STAGE/opt" | cut -f1)
cat > "$STAGE/DEBIAN/control" <<EOF2
Package: niatemu
Version: $VERSION
Section: x11
Priority: optional
Architecture: $ARCH
Installed-Size: $INSTALLED_SIZE
Maintainer: niatemu contributors
Depends: libfreetype6, libfontconfig1, libpixman-1-0, libharfbuzz0b, libx11-6, libxext6, libxkbcommon0, libwayland-client0, libwayland-cursor0, libegl1, libxrandr2, libxi6, libxcursor1, libxss1, libdbus-1-3, libdecor-0-0, libdecor-0-plugin-1-cairo
Description: low-memory security-hardened terminal emulator
 A C17 GUI terminal for Linux: pixman CPU rendering with
 HarfBuzz shaping, seccomp sandboxing, privilege-separated brokers,
 tabs/splits, images, ligatures, and formal-verification-backed core
 parsing. Memory footprint is a fraction of GPU terminal emulators.
EOF2

OUT="$ROOT/niatemu_${VERSION}_${ARCH}.deb"
dpkg-deb --build --root-owner-group "$STAGE" "$OUT"
echo "built: $OUT"
