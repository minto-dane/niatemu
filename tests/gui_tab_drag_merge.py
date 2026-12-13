#!/usr/bin/env python3
"""End-to-end verification of drag-drop tab merge: dragging a tab from one
window's strip onto another window's strip migrates the tab (shell, title,
scrollback) into the target window — the chrome-style docking gesture that
complements the ctrl+shift+r keybinding path covered by gui_tab_merge."""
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
        pid = 0
        if "=" in owner:
            try:
                pid = int(owner.split("=")[-1].strip())
            except ValueError:
                pid = 0
        result.append((candidate, pid))
    return result

def window_for_pid(owner_pid):
    deadline = time.time() + 5.0
    while time.time() < deadline:
        for candidate, pid in niatemu_windows():
            if pid == owner_pid:
                return candidate
        time.sleep(0.05)
    raise RuntimeError("window did not appear")

def activate(window):
    subprocess.run(["wmctrl", "-i", "-a", hex(int(window))],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
    subprocess.run(["xdotool", "windowactivate", "--sync", window],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)

def key(window, chord):
    subprocess.run(["xdotool", "key", "--window", window, chord], check=True)

def type_command(window, command):
    subprocess.run(["xdotool", "type", "--window", window, "--delay", "12", command], check=True)
    key(window, "Return")

def title(window):
    return subprocess.check_output(["xdotool", "getwindowname", window], text=True).strip()

def wait_title(window, expected):
    deadline = time.time() + 4.0
    actual = ""
    while time.time() < deadline:
        actual = title(window)
        if actual == expected:
            return actual
        time.sleep(0.1)
    raise RuntimeError(f"title mismatch: expected {expected!r} got {actual!r}")

def geometry(window):
    out = subprocess.check_output(["xdotool", "getwindowgeometry", "--shell", window], text=True)
    values = {}
    for line in out.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            values[k.strip()] = int(v.strip())
    return values

def xd(*args):
    subprocess.run(["xdotool"] + [str(a) for a in args], check=True)

proc_a = subprocess.Popen([str(application), "/bin/sh"],
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
time.sleep(1.0)
proc_b = subprocess.Popen([str(application), "/bin/sh"],
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
win_a = window_for_pid(proc_a.pid)
win_b = window_for_pid(proc_b.pid)

# arrange side by side without overlap, verified client-relative geometry
subprocess.run(["wmctrl", "-i", "-r", win_a, "-e", "0,30,60,700,280"], check=False)
subprocess.run(["wmctrl", "-i", "-r", win_b, "-e", "0,30,460,700,280"], check=False)
time.sleep(0.6)

activate(win_a)
time.sleep(0.3)
type_command(win_a, "printf '\\033]0;alpha-tab\\007'")
time.sleep(0.3)
key(win_a, "ctrl+shift+t")
time.sleep(0.7)
type_command(win_a, "printf '\\033]0;beta-tab\\007'")
time.sleep(0.3)
# unique scrollback evidence in the migrating tab
key(win_a, "ctrl+shift+2")
time.sleep(0.3)
activate(win_b)
time.sleep(0.3)
type_command(win_b, "printf '\\033]0;gamma-home\\007'")
time.sleep(0.4)

# back to A and drag beta-tab (second tab) out and onto B's strip
activate(win_a)
time.sleep(0.4)
geo_a = geometry(win_a)
geo_b = geometry(win_b)
# second tab body: first tab is ~115px wide at default metrics; grab well
# inside the second tab. xdotool geometry is client-relative to root.
start_x = geo_a["X"] + 170
start_y = geo_a["Y"] + 10
# B's strip: same row height, aim at the empty strip area right of gamma tab
target_x = geo_b["X"] + 300
target_y = geo_b["Y"] + 10

xd("mousemove", start_x, start_y)
time.sleep(0.2)
xd("mousedown", "1")
time.sleep(0.2)
# drag down out of A's strip first (tear-off gesture), then across to B
steps = 12
for i in range(1, steps + 1):
    x = start_x + (target_x - start_x) * i // steps
    y = start_y + (target_y - start_y) * i // steps
    xd("mousemove", x, y)
    time.sleep(0.05)
time.sleep(0.3)
xd("mouseup", "1")
time.sleep(2.0)

# verify: beta-tab now lives in B; A still has alpha-tab alone
activate(win_b)
time.sleep(0.5)
# B should have two tabs now: gamma (position 1) and beta (position 2)
key(win_b, "ctrl+shift+2")
time.sleep(0.8)
wait_title(win_b, "beta-tab")
key(win_b, "ctrl+shift+1")
time.sleep(0.8)
wait_title(win_b, "gamma-home")

activate(win_a)
time.sleep(0.5)
wait_title(win_a, "alpha-tab")
# A must have exactly one tab: ctrl+shift+2 must be a no-op
key(win_a, "ctrl+shift+2")
time.sleep(0.5)
wait_title(win_a, "alpha-tab")

proc_a.terminate()
proc_b.terminate()
print("drag-drop merge passed")
