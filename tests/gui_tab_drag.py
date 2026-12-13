#!/usr/bin/env python3
"""End-to-end verification of drag-to-reorder in the tab strip:
dragging the first tab past the centers of the other tabs must move it to
the end of the strip. verification reads the window title while stepping
through positions with ctrl+shift+N (1-based position selection), so the
check is immune to the strip renumbering labels after a reorder."""
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

os.environ["XDG_CONFIG_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-")
os.environ["XDG_STATE_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-state-")

import sys as _xsys, os as _xos
_xsys.path.insert(0, _xos.path.dirname(_xos.path.abspath(__file__)))
from gui_xserver import start_private_xserver, stop_private_xserver
_xserver = start_private_xserver()
os.environ["DISPLAY"] = _xserver[0]
import atexit as _xatexit
_xatexit.register(stop_private_xserver, *_xserver)

application = Path(sys.argv[1]).resolve()

def niatemu_windows():
    found = subprocess.run(
        ["xdotool", "search", "--class", "niatemu"],
        stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, check=False,
    ).stdout.split()
    result = []
    for candidate in found:
        owner = subprocess.run(
            ["xprop", "-id", candidate, "_NET_WM_PID"],
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, check=False,
        ).stdout
        pid = owner.split()[-1] if owner.split() else "0"
        result.append((candidate, int(pid)))
    return result

def activate_window(owner_pid):
    deadline = time.time() + 6.0
    while time.time() < deadline:
        for candidate, pid in niatemu_windows():
            if pid != owner_pid:
                continue
            subprocess.run(["wmctrl", "-i", "-a", hex(int(candidate))],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
            activated = subprocess.run(["xdotool", "windowactivate", "--sync", candidate],
                                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
            if activated.returncode == 0:
                return candidate
        time.sleep(0.05)
    raise RuntimeError("niatemu window did not appear")

def key(window, chord):
    subprocess.run(["xdotool", "key", "--window", window, chord], check=True)

def type_command(window, command):
    subprocess.run(["xdotool", "type", "--window", window, "--delay", "12", command], check=True)
    key(window, "Return")

def title(window):
    return subprocess.check_output(["xdotool", "getwindowname", window], text=True).strip()

def wait_title(window, expected):
    deadline = time.time() + 6.0
    actual = ""
    while time.time() < deadline:
        actual = title(window)
        if actual == expected:
            return
        time.sleep(0.05)
    raise AssertionError(f"expected window title {expected!r}, got {actual!r}")

def xdotool(*args):
    subprocess.run(["xdotool"] + [str(a) for a in args], check=True)

process = subprocess.Popen(
    [str(application), "/bin/sh"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
)
try:
    window = activate_window(process.pid)
    type_command(window, "printf '\\033]0;drag-alpha\\007'")
    wait_title(window, "drag-alpha")
    key(window, "ctrl+shift+t")
    time.sleep(0.6)
    type_command(window, "printf '\\033]0;drag-bravo\\007'")
    wait_title(window, "drag-bravo")
    key(window, "ctrl+shift+t")
    time.sleep(0.6)
    type_command(window, "printf '\\033]0;drag-charlie\\007'")
    wait_title(window, "drag-charlie")

    # position sanity: position 1 is alpha, position 3 is charlie
    key(window, "ctrl+shift+1")
    wait_title(window, "drag-alpha")
    key(window, "ctrl+shift+3")
    wait_title(window, "drag-charlie")

    # drag the first tab (leftmost) rightwards past both other tabs' centers.
    # the strip is at the top of the window; tab cells are ~12 cells wide so
    # 350px of travel lands well past the third tab's center in the default
    # window geometry
    xdotool("mousemove", "--window", window, "30", "8")
    time.sleep(0.25)
    xdotool("mousedown", "1")
    time.sleep(0.25)
    for step in range(1, 30):
        xdotool("mousemove", "--window", window, str(30 + step * 14), "8")
        time.sleep(0.05)
    time.sleep(0.4)
    xdotool("mouseup", "1")
    time.sleep(1.0)

    # alpha must now be the LAST position: position 3 shows alpha's title,
    # position 1 shows bravo
    key(window, "ctrl+shift+1")
    wait_title(window, "drag-bravo")
    key(window, "ctrl+shift+2")
    wait_title(window, "drag-charlie")
    key(window, "ctrl+shift+3")
    wait_title(window, "drag-alpha")
finally:
    process.terminate()
    try:
        process.wait(timeout=1.0)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=1.0)
print("real GUI tab drag reorder passed")
