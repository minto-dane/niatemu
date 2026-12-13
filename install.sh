#!/bin/sh
# niatemu easy installer: builds from source and installs into the user
# session (no root needed). Supports Debian 13, Ubuntu 22.04+, and other
# apt/dnf/pacman-based Linux distributions.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PREFIX="${NIATEMU_PREFIX:-$HOME/.local}"
# the prefix is embedded into generated shell code and the desktop file —
# refuse characters that would break quoting or inject into either
case "$PREFIX" in
    *'"'*|*"'"*|*'$'*|*'`'*|*'\'*|*'&'*|*';'*|*'|'*|*'('*|*')'*|*" "*)
        echo "NIATEMU_PREFIX contains characters unsafe for generated scripts: $PREFIX" >&2
        exit 1
        ;;
esac
# control characters (tab, newline) are equally unsafe but cannot appear in
# a shell case pattern — test them separately
if printf '%s' "$PREFIX" | grep -q '[[:cntrl:]]'; then
    echo "NIATEMU_PREFIX contains control characters" >&2
    exit 1
fi

need_cmd() { command -v "$1" >/dev/null 2>&1; }

install_build_deps() {
    if need_cmd apt-get; then
        PKGS="build-essential clang cmake meson ninja-build pkg-config wget git \
              libfreetype-dev libfontconfig-dev libpixman-1-dev libharfbuzz-dev \
              libutf8proc-dev libx11-dev libxext-dev libxcursor-dev libxi-dev \
              libxrandr-dev libxss-dev libxtst-dev libxkbcommon-dev libdecor-0-dev libwayland-dev \
              libegl1-mesa-dev libibus-1.0-dev libdbus-1-dev"
        if [ "$(id -u)" = 0 ]; then
            apt-get update -qq && apt-get install -y $PKGS
        elif need_cmd sudo; then
            sudo apt-get update -qq && sudo apt-get install -y $PKGS
        else
            echo "please install: $PKGS" >&2
        fi
    elif need_cmd dnf; then
        DPKGS="clang cmake meson ninja-build pkg-config wget \
               freetype-devel fontconfig-devel pixman-devel harfbuzz-devel \
               libutf8proc-devel libX11-devel libXext-devel libXcursor-devel \
               libXi-devel libXrandr-devel libXss-devel libxkbcommon-devel \
               wayland-devel mesa-libEGL-devel ibus-devel dbus-devel"
        if [ "$(id -u)" = 0 ]; then
            dnf install -y $DPKGS || true
        elif need_cmd sudo; then
            sudo dnf install -y $DPKGS || true
        else
            echo "please install: $DPKGS" >&2
        fi
    elif need_cmd pacman; then
        PPKGS="base-devel clang cmake meson ninja \
               pkg-config wget freetype2 fontconfig pixman harfbuzz libutf8proc \
               libx11 libxext libxcursor libxi libxrandr libxss libxkbcommon \
               wayland mesa ibus dbus"
        if [ "$(id -u)" = 0 ]; then
            pacman -S --needed --noconfirm $PPKGS || true
        elif need_cmd sudo; then
            sudo pacman -S --needed --noconfirm $PPKGS || true
        else
            echo "please install: $PPKGS" >&2
        fi
    fi
}

if [ "${1:-}" = "--deps-only" ]; then
    install_build_deps
    exit 0
fi

echo "==> installing build dependencies (skippable with NIATEMU_SKIP_DEPS=1)"
if [ "${NIATEMU_SKIP_DEPS:-0}" != 1 ]; then
    install_build_deps || echo "warning: dependency install incomplete; continuing"
fi

echo "==> building vendored SDL3/fcft (one-time, cached in .deps)"
sh "$ROOT/tools/build-deps.sh"

cd "$ROOT"
export PKG_CONFIG_PATH="$ROOT/.deps/fcft-shaped/lib/x86_64-linux-gnu/pkgconfig:$ROOT/.deps/sdl3/lib/pkgconfig:${PKG_CONFIG_PATH:-}"
# fcft may install into lib/ rather than lib/x86_64-linux-gnu on some distros
for pc in "$ROOT"/.deps/fcft-shaped/lib*/pkgconfig "$ROOT"/.deps/fcft-shaped/lib/*/pkgconfig; do
    [ -d "$pc" ] && PKG_CONFIG_PATH="$pc:$PKG_CONFIG_PATH"
done

echo "==> building niatemu"
# pick the newest available clang; fall back to cc (gcc accepts c17 too,
# and -Dwerror=false keeps distro-specific warnings non-fatal)
if [ -z "${CC:-}" ]; then
    for candidate in clang-23 clang-21 clang-20 clang-19 clang-18 clang-17 clang-16 clang-15 clang cc; do
        if command -v "$candidate" >/dev/null 2>&1; then CC="$candidate"; break; fi
    done
fi
if [ ! -d build-release ]; then
    CC="$CC" meson setup build-release --buildtype=release -Dwerror=false
fi
meson compile -C build-release

echo "==> installing into $PREFIX"
LIBDIR="$PREFIX/lib/niatemu"
mkdir -p "$LIBDIR" "$PREFIX/bin" "$PREFIX/share/icons/hicolor/256x256/apps" \
         "$PREFIX/share/applications"
rm -f "$LIBDIR/niatemu-bin" 2>/dev/null; cp build-release/niatemu "$LIBDIR/niatemu-bin"
# bundle the exact shared libraries the build linked against
cp -L "$ROOT"/.deps/sdl3/lib/libSDL3.so* "$LIBDIR/" 2>/dev/null || true
cp -L "$ROOT"/.deps/fcft-shaped/lib/x86_64-linux-gnu/libfcft.so* "$LIBDIR/" 2>/dev/null || \
    cp -L "$ROOT"/.deps/fcft-shaped/lib/libfcft.so* "$LIBDIR/" 2>/dev/null || true
# bundle libutf8proc: its soname differs across distributions (so.2 on
# ubuntu, so.3 on debian 13), so depending on the system package is fragile
UTF8PROC_LIB=$(ldd "$LIBDIR/niatemu-bin" 2>/dev/null | sed -n 's/.*=> \(libutf8proc[^ ]*\).*/\1/p' | head -1)
if [ -z "$UTF8PROC_LIB" ]; then
    UTF8PROC_LIB=$(ldd "$LIBDIR/niatemu-bin" 2>/dev/null | sed -n 's/.*=> \([^ ]*libutf8proc[^ ]*\).*/\1/p' | head -1)
fi
[ -n "$UTF8PROC_LIB" ] && cp -L "$UTF8PROC_LIB" "$LIBDIR/" 2>/dev/null || true

cat > "$PREFIX/bin/niatemu" <<EOF2
#!/bin/sh
exec env LD_LIBRARY_PATH="$LIBDIR\${LD_LIBRARY_PATH:+:\$LD_LIBRARY_PATH}" "$LIBDIR/niatemu-bin" "\$@"
EOF2
chmod +x "$PREFIX/bin/niatemu" "$LIBDIR/niatemu-bin"

cp resources/niatemu-256.png "$PREFIX/share/icons/hicolor/256x256/apps/niatemu.png"
sed "s|^Exec=niatemu|Exec=$PREFIX/bin/niatemu|" resources/niatemu.desktop \
    > "$PREFIX/share/applications/niatemu.desktop"

echo ""
echo "installed: $PREFIX/bin/niatemu"
echo "run it now, or find 'niatemu' in your application launcher."
echo "(make sure $PREFIX/bin is in your PATH)"
