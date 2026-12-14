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
MULTIARCH=$(dpkg-architecture -qDEB_HOST_MULTIARCH 2>/dev/null || gcc -print-multiarch 2>/dev/null || echo x86_64-linux-gnu)
export PKG_CONFIG_PATH="$ROOT/.deps/fcft-shaped/lib/$MULTIARCH/pkgconfig:$ROOT/.deps/sdl3/lib/pkgconfig:${PKG_CONFIG_PATH:-}"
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
    CC="$CC" meson setup build-release --buildtype=release -Dwerror=true
fi
# the shipped binary must carry the runtime-checking instrumentation — a
# build directory configured before the option existed (or manually with
# none) would silently downgrade every install. reconfigure rather than
# trust whatever happens to be there
meson configure build-release -Druntime_checks=maximum -Dwerror=true >/dev/null 2>&1 || true
meson compile -C build-release

echo "==> installing into $PREFIX"
LIBDIR="$PREFIX/lib/niatemu"
mkdir -p "$LIBDIR" "$PREFIX/bin" "$PREFIX/share/icons/hicolor/256x256/apps" \
         "$PREFIX/share/applications"
# ship the isolated build when both halves are available: niatemu-iso is the
# ui process and niatemu-parser is the fil-c memory-safe parser process —
# this is the configuration where escape-sequence handling is structurally
# memory-safe. fall back to the monolithic binary only when the fil-c
# toolchain was not present at build time.
if [ -x build-release/niatemu-iso ] && [ -x build-release/niatemu-parser ]; then
    rm -f "$LIBDIR/niatemu-bin" 2>/dev/null; cp build-release/niatemu-iso "$LIBDIR/niatemu-bin"
    cp build-release/niatemu-parser "$LIBDIR/niatemu-parser"
    # the parser is a fil-c binary: its interpreter (ld-fil1) and runtime
    # libraries (libpizlo/libyolo*/libc.so.6666/...) live in /opt/fil on the
    # build machine but do not exist on user machines. bundle the runtime
    # privately and rewrite the interpreter + rpath so the parser is fully
    # self-contained. verified: runs with /opt/fil absent.
    # runtime library source: system /opt/fil install or the vendored
    # toolchain extracted by build-deps.sh — the sonames differ between
    # them (libc.so.6666 vs libc.so), so copy exactly what the parser
    # binary declares as NEEDED plus the loader itself
    FILRT=""
    LD_FIL=""
    for cand in /opt/fil/lib "$ROOT/.deps/filc-toolchain/pizfix/lib"; do
        for loader in "$cand"/ld-fil1-*.so; do
            [ -f "$loader" ] && FILRT="$cand" && LD_FIL="$loader" && break
        done
        [ -n "$FILRT" ] && break
    done
    if [ -n "$FILRT" ]; then
        mkdir -p "$LIBDIR/fil-rt"
        cp -L "$LD_FIL" "$LIBDIR/fil-rt/" 2>/dev/null || true
        # copy the parser's direct deps plus the transitive closure (the
        # fil-c runtime libs depend on each other); iterate to a fixed point
        NEEDED_LIBS=$(readelf -d "$LIBDIR/niatemu-parser" 2>/dev/null | sed -n 's/.*Shared library: \[\(.*\)\].*/\1/p')
        TODO="$NEEDED_LIBS"
        for round in 1 2 3 4; do
            NEXT=""
            for lib in $TODO; do
                if [ -f "$FILRT/$lib" ] && [ ! -f "$LIBDIR/fil-rt/$lib" ]; then
                    cp -L "$FILRT/$lib" "$LIBDIR/fil-rt/" 2>/dev/null || true
                    TRANS=$(readelf -d "$LIBDIR/fil-rt/$lib" 2>/dev/null | sed -n 's/.*Shared library: \[\(.*\)\].*/\1/p')
                    NEXT="$NEXT $TRANS"
                fi
            done
            TODO="$NEXT"
            case "$TODO" in
                ""|*" ")[ -z "$(printf '%s' "$TODO" | tr -d ' ')" ] && break ;;
            esac
        done
        LD_FIL_BASE=$(basename "$LD_FIL")
        if [ -f "$LIBDIR/fil-rt/$LD_FIL_BASE" ]; then
            if ! need_cmd patchelf; then
                echo "error: patchelf is required to relocate the fil-c parser runtime." >&2
                echo "       install it (apt/dnf/pacman: patchelf) or the parser would" >&2
                echo "       silently depend on /opt/fil existing on this machine." >&2
                exit 1
            fi
            patchelf --set-interpreter "$LIBDIR/fil-rt/$LD_FIL_BASE" \
                     --set-rpath "$LIBDIR/fil-rt" "$LIBDIR/niatemu-parser"
        fi
    fi
else
    echo "warning: fil-c parser not built — installing the non-isolated binary." >&2
    echo "         memory-safe parser isolation requires the fil-c toolchain." >&2
    rm -f "$LIBDIR/niatemu-bin" 2>/dev/null; cp build-release/niatemu "$LIBDIR/niatemu-bin"
fi
# bundle the exact shared libraries the build linked against
cp -L "$ROOT"/.deps/sdl3/lib/libSDL3.so* "$LIBDIR/" 2>/dev/null || true
MULTIARCH=$(dpkg-architecture -qDEB_HOST_MULTIARCH 2>/dev/null || gcc -print-multiarch 2>/dev/null || echo x86_64-linux-gnu)
cp -L "$ROOT"/.deps/fcft-shaped/lib/"$MULTIARCH"/libfcft.so* "$LIBDIR/" 2>/dev/null || \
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
# crash capture without any resident daemon: stderr is tee'd nowhere and
# costs nothing on a clean run; the shell itself decides at exit time
# whether anything worth keeping was produced. sanitizer reports, fil-c
# parser panics and fatal diagnostics all write stderr, so this captures
# every crash class with zero overhead in the success path.
NIATEMU_CRASH_DIR="\${XDG_STATE_HOME:-\$HOME/.local/state}/niatemu/crashes"
mkdir -p "\$NIATEMU_CRASH_DIR" 2>/dev/null || true
NIATEMU_CRASH_LOG="\$NIATEMU_CRASH_DIR/last-crash.log"
NIATEMU_TMP_LOG="\$NIATEMU_CRASH_DIR/.running-\$\$.log"
# asan runtime hardening beyond the compile-time defaults: use-after-return
# detection and invalid-pointer-pair checks are opt-in runtime flags because
# they cost memory — exactly the trade the user accepted. only applied when
# the user has not set their own options
if [ -z "\${ASAN_OPTIONS:-}" ]; then
    ASAN_OPTIONS="detect_stack_use_after_return=1:detect_invalid_pointer_pairs=2:strict_string_checks=1:check_initialization_order=true:abort_on_error=1:detect_leaks=0"
    export ASAN_OPTIONS
fi
env LD_LIBRARY_PATH="$LIBDIR\${LD_LIBRARY_PATH:+:\$LD_LIBRARY_PATH}" "$LIBDIR/niatemu-bin" "\$@" 2>"\$NIATEMU_TMP_LOG"
NIATEMU_RC=\$?
if [ -s "\$NIATEMU_TMP_LOG" ]; then
    NIATEMU_FINAL="\$NIATEMU_CRASH_DIR/crash-\$(date +%Y%m%d-%H%M%S)-\$\$.log"
    mv "\$NIATEMU_TMP_LOG" "\$NIATEMU_FINAL" 2>/dev/null || true
    cp "\$NIATEMU_FINAL" "\$NIATEMU_CRASH_LOG" 2>/dev/null || true
else
    rm -f "\$NIATEMU_TMP_LOG"
fi
exit \$NIATEMU_RC
EOF2
chmod +x "$PREFIX/bin/niatemu" "$LIBDIR/niatemu-bin"

cp resources/niatemu-256.png "$PREFIX/share/icons/hicolor/256x256/apps/niatemu.png"
sed "s|^Exec=niatemu|Exec=$PREFIX/bin/niatemu|" resources/niatemu.desktop \
    > "$PREFIX/share/applications/niatemu.desktop"

echo ""
echo "installed: $PREFIX/bin/niatemu"
echo "run it now, or find 'niatemu' in your application launcher."
echo "(make sure $PREFIX/bin is in your PATH)"
