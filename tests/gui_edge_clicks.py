#!/usr/bin/env python3
"""Clicking the window padding must not convert negative window-local
coordinates to unsigned. With a wide padding every click left of the grid
produces a negative padded offset; the divider hit-test used to cast that
float directly to uint16_t, which is undefined behavior and aborts sanitizer
builds. The window must survive padding clicks and keep its shell responsive.
"""
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

os.environ["XDG_CONFIG_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-")
os.environ["XDG_STATE_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-state-")

import sys as _xsys
import os as _xos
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
        if "=" not in owner:
            continue
        try:
            pid = int(owner.split("=")[-1].strip())
        except ValueError:
            continue
        result.append((candidate, pid))
    return result


def window_for_pid(owner_pid, timeout=6.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        for candidate, pid in niatemu_windows():
            if pid == owner_pid:
                subprocess.run(["wmctrl", "-i", "-a", hex(int(candidate))],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
                subprocess.run(["xdotool", "windowactivate", "--sync", candidate],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
                return candidate
        time.sleep(0.05)
    raise RuntimeError("niatemu window did not appear")


def key(window, chord):
    subprocess.run(["xdotool", "key", "--window", window, chord], check=True)


def type_command(window, command):
    subprocess.run(["xdotool", "type", "--window", window, "--delay", "10", command], check=True)
    key(window, "Return")


def title(window):
    return subprocess.check_output(["xdotool", "getwindowname", window], text=True).strip()


def wait_title(window, expected, timeout=6.0):
    deadline = time.time() + timeout
    actual = ""
    while time.time() < deadline:
        actual = title(window)
        if actual == expected:
            return
        time.sleep(0.05)
    raise AssertionError(f"expected title {expected!r}, got {actual!r}")


def geometry(window):
    out = subprocess.check_output(["xdotool", "getwindowgeometry", "--shell", window], text=True)
    values = {}
    for line in out.splitlines():
        if "=" in line:
            key_name, value = line.split("=", 1)
            values[key_name] = int(value)
    return values


temporary = tempfile.TemporaryDirectory(prefix="niatemu-edgeconfig-")
config = Path(temporary.name) / "config.ini"
# a wide padding makes every left-edge click a large negative padded offset
config.write_text("window_padding_x=100\nwindow_padding_y=100\nfont_size=12\n")
env = os.environ.copy()
env["NIATEMU_CONFIG"] = str(config)
process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL, env=env)
try:
    window = window_for_pid(process.pid)
    size = geometry(window)
    width = size.get("WIDTH", 0)
    height = size.get("HEIGHT", 0)
    if width <= 4 or height <= 4:
        raise AssertionError(f"unexpected window geometry {size}")
    content_y = height // 2
    # padding clicks on the left and at the bottom edge, then a tiny drag
    # through the padding; all of these used to reach the negative cast.
    for x, y in ((2, content_y), (0, height - 2), (1, content_y + 8)):
        subprocess.run(["xdotool", "mousemove", "--window", window, str(x), str(y)], check=True)
        subprocess.run(["xdotool", "click", "1"], check=True)
        time.sleep(0.1)
    subprocess.run(["xdotool", "mousemove", "--window", window, "2", str(content_y)], check=True)
    subprocess.run(["xdotool", "mousedown", "1"], check=True)
    subprocess.run(["xdotool", "mousemove", "--window", window, "4", str(content_y + 10)], check=True)
    subprocess.run(["xdotool", "mouseup", "1"], check=True)
    time.sleep(0.2)
    if process.poll() is not None:
        raise AssertionError(f"niatemu exited with {process.returncode} after padding clicks")
    if not niatemu_windows():
        raise AssertionError("niatemu window disappeared after padding clicks")
    type_command(window, "printf '\\033]0;edge-alive\\007'")
    wait_title(window, "edge-alive")
finally:
    process.terminate()
    try:
        process.wait(timeout=1.0)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=1.0)
temporary.cleanup()
print("real GUI padding clicks stay safe")
