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

cp "$SRC_PREFIX"/lib/niatemu/* "$STAGE/opt/niatemu/"
# libdecor loads its GTK plugin by preference when present: the GTK stack
# costs tens of megabytes of RSS and performs runtime file IO that crashes
# under the seccomp sandbox. Point libdecor at a directory containing only
# the cairo plugin (a symlink, resolved against the target system's own
# plugin so ABI always matches) so decorations stay cheap and sandbox-safe.
mkdir -p "$STAGE/opt/niatemu/libdecor-plugins"
ln -s /usr/lib/x86_64-linux-gnu/libdecor/plugins-1/libdecor-cairo.so \
    "$STAGE/opt/niatemu/libdecor-plugins/libdecor-cairo.so"
cat > "$STAGE/usr/bin/niatemu" <<'EOF2'
#!/bin/sh
exec env LD_LIBRARY_PATH="/opt/niatemu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
    LIBDECOR_PLUGIN_DIR=/opt/niatemu/libdecor-plugins \
    /opt/niatemu/niatemu-bin "$@"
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
Architecture: amd64
Installed-Size: $INSTALLED_SIZE
Maintainer: niatemu contributors
Depends: libfreetype6, libfontconfig1, libpixman-1-0, libharfbuzz0b, libx11-6, libxext6, libxkbcommon0, libwayland-client0, libwayland-cursor0, libegl1, libxrandr2, libxi6, libxcursor1, libxss1, libdbus-1-3, libdecor-0-0, libdecor-0-plugin-1-cairo
Description: low-memory security-hardened terminal emulator
 A C17 GUI terminal for Linux and FreeBSD: pixman CPU rendering with
 HarfBuzz shaping, seccomp sandboxing, privilege-separated brokers,
 tabs/splits, images, ligatures, and formal-verification-backed core
 parsing. Memory footprint is a fraction of GPU terminal emulators.
EOF2

OUT="$ROOT/niatemu_${VERSION}_amd64.deb"
dpkg-deb --build --root-owner-group "$STAGE" "$OUT"
echo "built: $OUT"
