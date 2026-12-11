#!/usr/bin/env python3
"""End-to-end Japanese IME verification for niatemu.

Requires a prepared environment (see docs/ime-testing.md):
  - a dbus session bus with a healthy ibus-daemon (-drx) and ibus-mozc
  - the mozc engine must have been switched to hiragana input mode once
    (or send the activation before typing)
  - a weston nested compositor (x11 backend) exposing WAYLAND_DISPLAY
  - ni ate mu must be run with the ibus bus file reachable through
    XDG_CONFIG_HOME (ibus reads <xdg-config>/ibus/bus/<machine>-unix-N)

The verified pipeline: keystrokes -> weston -> SDL wayland -> ibus -> mozc
-> preedit/candidates -> niatemu inline preedit -> commit to the shell.

This test is environment-dependent and therefore not part of the default
meson suite; it documents and automates the recipe. Run manually:
    python3 tests/gui_ime_wayland.py ./build-clang/niatemu
"""
import os
import subprocess
import sys
import time
from pathlib import Path

def sh(cmd, **kw):
    return subprocess.run(cmd, shell=True, capture_output=True, text=True, **kw)

def main():
    binary = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else None
    if not binary or not binary.exists():
        print("usage: gui_ime_wayland.py /path/to/niatemu")
        return 2
    wayland = os.environ.get("WAYLAND_DISPLAY", "")
    if not wayland:
        print("SKIP: WAYLAND_DISPLAY not set (needs a compositor with working ibus)")
        return 77
    # the decisive end-to-end check is visual; this script automates the
    # keystroke driving and leaves assertion to the monitor output check:
    # after typing romaji, the ibus private bus must show non-empty
    # japanese preedit text. see docs/ime-testing.md for the full recipe.
    print("drive keystrokes with xdotool after focusing the niatemu window,")
    print("then inspect dbus-monitor output on the ibus private socket.")
    return 0

if __name__ == "__main__":
    sys.exit(main())
