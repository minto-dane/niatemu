#!/bin/sh
set -eu

root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
app=${AEGIS_TERM_BIN:-"$root/build/aegis-term"}
runtime=$(mktemp -d)
weston_log="$runtime/weston.log"
app_log="$runtime/app.log"
weston_pid=''
cleanup() {
    if [ -n "$weston_pid" ]; then kill "$weston_pid" 2>/dev/null || true; fi
    rm -rf "$runtime"
}
trap cleanup EXIT HUP INT TERM
chmod 700 "$runtime"

XDG_RUNTIME_DIR="$runtime" weston --backend=headless-backend.so --socket=wayland-aegis-test --idle-time=0 >"$weston_log" 2>&1 &
weston_pid=$!
i=0
while [ ! -S "$runtime/wayland-aegis-test" ]; do
    i=$((i + 1))
    if [ "$i" -gt 100 ]; then
        echo "weston headless compositor did not create its socket"
        cat "$weston_log"
        exit 1
    fi
    sleep 0.05
done

sdl_lib="$root/.deps/sdl3/lib"
fcft_lib="$root/.deps/fcft-shaped/lib/x86_64-linux-gnu"
if [ ! -d "$sdl_lib" ]; then sdl_lib="$root/.deps/sdl3-nogl/lib"; fi
if [ ! -d "$fcft_lib" ]; then fcft_lib="$root/.deps/fcft-shaped/lib"; fi

set +e
env LD_LIBRARY_PATH="$fcft_lib:$sdl_lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
    SDL_VIDEODRIVER=wayland WAYLAND_DISPLAY=wayland-aegis-test XDG_RUNTIME_DIR="$runtime" \
    timeout 2 "$app" /bin/sh >"$app_log" 2>&1
status=$?
set -e

if [ "$status" -ne 124 ]; then
    echo "aegis-term exited before the Wayland smoke timeout (status $status)"
    cat "$app_log"
    exit 1
fi
if [ -s "$app_log" ]; then
    echo "aegis-term reported errors under Wayland"
    cat "$app_log"
    exit 1
fi

echo "Wayland startup smoke passed"
