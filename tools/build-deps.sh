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
if ! grep -q Wayland_CreateWindowFramebuffer "$SRC/SDL3-3.4.22/src/video/wayland/SDL_waylandvideo.c" 2>/dev/null; then
    # wl_shm window framebuffer: software presentation on wayland without any
    # GL driver stack. local packaging infrastructure, not an upstream
    # contribution.
    patch -p1 -d "$SRC/SDL3-3.4.22" < "$ROOT/patches/sdl-wayland-shm-framebuffer.patch"
fi
# a build dir configured against a different source tree (e.g. moved
# checkouts) poisons cmake permanently; drop it so re-runs are idempotent
if [ -f "$DEPS/sdl3-build/CMakeCache.txt" ] && \
   ! grep -q "CMAKE_HOME_DIRECTORY:INTERNAL=$SRC/SDL3-3.4.22" "$DEPS/sdl3-build/CMakeCache.txt" 2>/dev/null; then
    rm -rf "$DEPS/sdl3-build"
fi
cmake -S "$SRC/SDL3-3.4.22" -B "$DEPS/sdl3-build" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$DEPS/sdl3" \
    -DSDL_AUDIO=OFF -DSDL_CAMERA=OFF -DSDL_HAPTIC=OFF -DSDL_JOYSTICK=OFF \
    -DSDL_OPENGL=ON -DSDL_OPENGLES=ON -DSDL_SENSOR=OFF -DSDL_VULKAN=OFF
cmake --build "$DEPS/sdl3-build" --parallel
cmake --install "$DEPS/sdl3-build"

if [ ! -f "$SRC/fcft-3.3.3.tar.gz" ]; then
    wget -q https://codeberg.org/dnkl/fcft/archive/3.3.3.tar.gz -O "$SRC/fcft-3.3.3.tar.gz"
fi
if [ ! -d "$SRC/fcft" ]; then
    mkdir -p "$SRC/fcft"
    tar -xzf "$SRC/fcft-3.3.3.tar.gz" -C "$SRC/fcft" --strip-components=1
fi
if ! grep -q fcft_set_memory_face_loader "$SRC/fcft/fcft/fcft.h"; then
    patch -p1 -d "$SRC/fcft" < "$ROOT/patches/fcft-memory-face-loader.patch"
fi
meson setup "$DEPS/fcft-build" "$SRC/fcft" \
    --prefix="$DEPS/fcft-shaped" \
    -Dsvg-backend=none -Ddocs=disabled \
    -Dgrapheme-shaping=enabled -Drun-shaping=enabled -Dexamples=false \
    --reconfigure
meson compile -C "$DEPS/fcft-build"
meson install -C "$DEPS/fcft-build"

mkdir -p "$DEPS/tla"
if [ ! -f "$DEPS/tla/tla2tools.jar" ]; then
    wget -q https://github.com/tlaplus/tlaplus/releases/download/v1.8.0/tla2tools.jar -O "$DEPS/tla/tla2tools.jar"
fi
echo '28db9aefb82351b746c3d87cfab58a9c82ae704ebcc9ee7544b79e68462d6f1b  '"$DEPS/tla/tla2tools.jar" | sha256sum -c - >/dev/null

FCFT_PKGCONFIG_DIR=$(dirname "$(find "$DEPS/fcft-shaped" -name fcft.pc | head -n 1)")
SDL_PKGCONFIG_DIR=$(dirname "$(find "$DEPS/sdl3" -name sdl3.pc | head -n 1)")
FCFT_LIBDIR=$(dirname "$FCFT_PKGCONFIG_DIR")
SDL_LIBDIR=$(dirname "$SDL_PKGCONFIG_DIR")

cat <<EOF
Use:
export PKG_CONFIG_PATH="$FCFT_PKGCONFIG_DIR:$SDL_PKGCONFIG_DIR:\$PKG_CONFIG_PATH"
export LD_LIBRARY_PATH="$FCFT_LIBDIR:$SDL_LIBDIR:\$LD_LIBRARY_PATH"
EOF
