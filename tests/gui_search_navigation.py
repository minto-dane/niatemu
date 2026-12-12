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

from PIL import Image, ImageChops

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

def type_text(window, text):
    subprocess.run(["xdotool", "type", "--window", window, "--delay", "15", text], check=True)

def type_command(window, command):
    type_text(window, command)
    key(window, "Return")

def shot(window, path):
    subprocess.run(["import", "-window", window, str(path)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)

def difference(left, right):
    a = Image.open(left).convert("RGB")
    b = Image.open(right).convert("RGB")
    return sum(1 for pixel in ImageChops.difference(a, b).getdata() if pixel != (0, 0, 0))

with tempfile.TemporaryDirectory(prefix="niatemu-searchnav-") as directory:
    root = Path(directory)
    first = root / "first.png"
    second = root / "second.png"
    process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        window = activate_window(process.pid)
        type_command(window, "printf 'Alpha-old\\n'")
        type_command(window, "printf 'filler-line\\n%.0s' 1 2 3 4 5 6 7 8")
        type_command(window, "printf 'Alpha-new\\n'")
        time.sleep(0.3)
        key(window, "ctrl+shift+f")
        type_text(window, "alpha")
        time.sleep(0.35)
        shot(window, first)
        key(window, "Return")
        time.sleep(0.35)
        shot(window, second)
        delta = difference(first, second)
        if delta < 50:
            raise AssertionError(f"search next did not move viewport/highlight enough: {delta} pixels")
        key(window, "Escape")
    finally:
        process.terminate()
        try:
            process.wait(timeout=1.0)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=1.0)
print("real GUI search navigation passed")
