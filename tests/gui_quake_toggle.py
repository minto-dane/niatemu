#!/usr/bin/env python3
"""Quake-style dropdown: the quake_toggle action must hide the window and show it again."""
import subprocess
import sys
import tempfile
import time
import os
from pathlib import Path

# test isolation: each test instance gets its own config/state directory so
# session-restore state cannot leak between tests and multiply windows
os.environ["XDG_CONFIG_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-")
os.environ["XDG_STATE_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-state-")


application = Path(sys.argv[1]).resolve()

def activate_window(owner_pid):
    deadline = time.time() + 3.0
    while time.time() < deadline:
        found = subprocess.run(
            ["xdotool", "search", "--class", "niatemu"],
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, check=False,
        ).stdout.split()
        for candidate in found:
            owner = subprocess.run(
                ["xprop", "-id", candidate, "_NET_WM_PID"],
                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, check=False,
            ).stdout
            if str(owner_pid) in owner:
                subprocess.run(["xdotool", "windowactivate", "--sync", candidate],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
                return candidate
        time.sleep(0.05)
    raise RuntimeError("niatemu window did not appear")

def map_state(window):
    out = subprocess.run(["xwininfo", "-id", window], stdout=subprocess.PIPE,
                         stderr=subprocess.DEVNULL, text=True, check=False).stdout
    for line in out.splitlines():
        if "Map State:" in line:
            return line.split(":", 1)[1].strip()
    return ""

with tempfile.TemporaryDirectory(prefix="niatemu-quake-") as directory:
    config = Path(directory) / "config.ini"
    config.write_text("keybind=ctrl+shift+q=quake_toggle\n")
    env = os.environ.copy()
    env["NIATEMU_CONFIG"] = str(config)
    process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, env=env)
    try:
        window = activate_window(process.pid)
        time.sleep(0.4)
        deadline = time.time() + 2.0
        initial = ""
        while time.time() < deadline and not initial:
            initial = map_state(window)
            time.sleep(0.1)
        if not initial:
            raise AssertionError("window map state never became readable")
        # The toggle must flip the window's visibility regardless of the starting state.
        subprocess.run(["xdotool", "key", "--window", window, "ctrl+shift+q"], check=True)
        deadline = time.time() + 2.0
        flipped = False
        while time.time() < deadline:
            current = map_state(window)
            if current and current != initial:
                flipped = True
                break
            time.sleep(0.1)
        if not flipped:
            raise AssertionError(f"quake toggle did not flip visibility (stayed {initial!r})")
        # And flipping again must restore the original state.
        subprocess.run(["xdotool", "key", "--window", window, "ctrl+shift+q"], check=True)
        deadline = time.time() + 2.0
        restored = False
        while time.time() < deadline:
            if map_state(window) == initial:
                restored = True
                break
            time.sleep(0.1)
        if not restored:
            raise AssertionError(f"second quake toggle did not restore visibility (state: {map_state(window)})")
    finally:
        process.terminate()
        try:
            process.wait(timeout=1.0)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=1.0)
print("real GUI quake toggle passed")
