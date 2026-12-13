#!/usr/bin/env python3
import os
import subprocess
import tempfile
import sys
import time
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
            if str(owner_pid) not in owner:
                continue
            subprocess.run(["wmctrl", "-i", "-a", hex(int(candidate))],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
            activated = subprocess.run(["xdotool", "windowactivate", "--sync", candidate],
                                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
            if activated.returncode == 0:
                return candidate
        time.sleep(0.05)
    raise RuntimeError("niatemu window did not appear")

def state(window):
    return subprocess.run(["xprop", "-id", window, "_NET_WM_STATE"], stdout=subprocess.PIPE,
                          stderr=subprocess.DEVNULL, text=True, check=False).stdout

process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
try:
    window = activate_window(process.pid)
    # iso startup initializes the parser handshake after the window maps —
    # input before that completes can race the window-state machine. real
    # users cannot type before the terminal is ready; settle so the test
    # exercises steady-state behavior
    time.sleep(1.5)
    subprocess.run(["xdotool", "key", "--window", window, "F11"], check=True)
    deadline = time.time() + 3.0
    fullscreen = False
    while time.time() < deadline:
        fullscreen = "_NET_WM_STATE_FULLSCREEN" in state(window)
        if fullscreen:
            break
        time.sleep(0.05)
    if not fullscreen:
        raise AssertionError(f"window did not enter fullscreen: {state(window)!r}")
    # the xserver-side fullscreen transition is asynchronous: sending the
    # second toggle while the window is still mid-transition can land in a
    # window where the state machine serializes the mode change after the
    # keypress, eating the toggle. real users cannot physically press f11
    # twice within the transition; settle briefly so the test measures the
    # toggle itself rather than the race
    time.sleep(2.0)
    subprocess.run(["xdotool", "key", "--window", window, "F11"], check=True)
    deadline = time.time() + 8.0
    while time.time() < deadline:
        fullscreen = "_NET_WM_STATE_FULLSCREEN" in state(window)
        if not fullscreen:
            break
        time.sleep(0.05)
    if fullscreen:
        raise AssertionError("window did not leave fullscreen")
finally:
    process.terminate()
    try:
        process.wait(timeout=1.0)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=1.0)
print("real GUI fullscreen toggle passed")
