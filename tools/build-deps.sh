#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
DEPS="$ROOT/.deps"
SRC="$DEPS/src"
mkdir -p "$SRC"

if [ ! -f "$SRC/SDL3-3.4.22.tar.gz" ]; then
    wget -q https://github.com/libsdl-org/SDL/releases/download/release-3.4.22/SDL3-3.4.22.tar.gz -O "$SRC/SDL3-3.4.22.tar.gz"
fi
if [ ! -d "$SRC/SDL3-3.4.22" ]; then
    mkdir -p "$SRC/SDL3-3.4.22"
    tar -xzf "$SRC/SDL3-3.4.22.tar.gz" -C "$SRC/SDL3-3.4.22" --strip-components=1
fi
cmake -S "$SRC/SDL3-3.4.22" -B "$DEPS/sdl3-build-nogl" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$DEPS/sdl3-nogl" \
    -DSDL_AUDIO=OFF -DSDL_CAMERA=OFF -DSDL_HAPTIC=OFF -DSDL_JOYSTICK=OFF \
    -DSDL_OPENGL=OFF -DSDL_OPENGLES=OFF -DSDL_SENSOR=OFF -DSDL_VULKAN=OFF
cmake --build "$DEPS/sdl3-build-nogl" --parallel
cmake --install "$DEPS/sdl3-build-nogl"

if [ ! -f "$SRC/fcft-3.3.3.tar.gz" ]; then
    wget -q https://codeberg.org/dnkl/fcft/archive/3.3.3.tar.gz -O "$SRC/fcft-3.3.3.tar.gz"
fi
if [ ! -d "$SRC/fcft" ]; then
    mkdir -p "$SRC/fcft"
    tar -xzf "$SRC/fcft-3.3.3.tar.gz" -C "$SRC/fcft" --strip-components=1
fi
meson setup "$DEPS/fcft-build" "$SRC/fcft" \
    --prefix="$DEPS/fcft-shaped" \
    -Dsvg-backend=none -Ddocs=disabled \
    -Dgrapheme-shaping=enabled -Drun-shaping=enabled -Dexamples=false \
    --reconfigure
meson compile -C "$DEPS/fcft-build"
meson install -C "$DEPS/fcft-build"

FCFT_PKGCONFIG_DIR=$(dirname "$(find "$DEPS/fcft-shaped" -name fcft.pc | head -n 1)")
SDL_PKGCONFIG_DIR=$(dirname "$(find "$DEPS/sdl3-nogl" -name sdl3.pc | head -n 1)")
FCFT_LIBDIR=$(dirname "$FCFT_PKGCONFIG_DIR")
SDL_LIBDIR=$(dirname "$SDL_PKGCONFIG_DIR")

cat <<EOF
Use:
export PKG_CONFIG_PATH="$FCFT_PKGCONFIG_DIR:$SDL_PKGCONFIG_DIR:\$PKG_CONFIG_PATH"
export LD_LIBRARY_PATH="$FCFT_LIBDIR:$SDL_LIBDIR:\$LD_LIBRARY_PATH"
EOF
