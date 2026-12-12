#!/usr/bin/env python3
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

# test isolation: each test instance gets its own config/state directory so
# session-restore state cannot leak between tests and multiply windows
os.environ["XDG_CONFIG_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-")
os.environ["XDG_STATE_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-state-")

# isolation: private Xvfb so overlapping windows/focus from other tests cannot
# steal clicks; see gui_xserver.py
import sys as _xsys, os as _xos
_xsys.path.insert(0, _xos.path.dirname(_xos.path.abspath(__file__)))
from gui_xserver import start_private_xserver, stop_private_xserver
_xserver = start_private_xserver()
os.environ["DISPLAY"] = _xserver[0]
import atexit as _xatexit
_xatexit.register(stop_private_xserver, *_xserver)

from PIL import Image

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

def key(window, chord):
    subprocess.run(["xdotool", "key", "--window", window, chord], check=True)

def type_command(window, command):
    subprocess.run(["xdotool", "type", "--window", window, "--delay", "12", command], check=True)
    key(window, "Return")

def shot(window, path):
    subprocess.run(["import", "-window", window, str(path)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)

def hint_pixels(path):
    image = Image.open(path).convert("RGB")
    # accent-badge blue: the rounded hint badges blend the accent color over the background
    return sum(1 for r, g, b in image.getdata()
               if 70 <= r <= 115 and 110 <= g <= 155 and 165 <= b <= 215)

with tempfile.TemporaryDirectory(prefix="niatemu-hints-") as directory:
    before_path = Path(directory) / "before.png"
    after_path = Path(directory) / "after.png"
    process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        window = activate_window(process.pid)
        type_command(window, "printf '\\033]8;;https://example.com\\007example-link\\033]8;;\\007\\n'")
        time.sleep(0.5)
        shot(window, before_path)
        key(window, "ctrl+shift+o")
        time.sleep(0.35)
        shot(window, after_path)
        before = hint_pixels(before_path)
        after = hint_pixels(after_path)
        if after <= before:
            raise AssertionError(f"hint overlay pixels did not increase: {before} -> {after}")
        key(window, "Escape")
    finally:
        process.terminate()
        try:
            process.wait(timeout=1.0)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=1.0)
print("real GUI URL hints passed")
