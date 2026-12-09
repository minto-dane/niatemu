#!/usr/bin/env python3
import subprocess
import sys
import time
from pathlib import Path

application = Path(sys.argv[1]).resolve()

def activate_window(owner_pid):
    deadline = time.time() + 3.0
    while time.time() < deadline:
        found = subprocess.run(
            ["xdotool", "search", "--class", "aegis-term"],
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
    raise RuntimeError("aegis-term window did not appear")

def state(window):
    return subprocess.run(["xprop", "-id", window, "_NET_WM_STATE"], stdout=subprocess.PIPE,
                          stderr=subprocess.DEVNULL, text=True, check=False).stdout

process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
try:
    window = activate_window(process.pid)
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
    subprocess.run(["xdotool", "key", "--window", window, "F11"], check=True)
    deadline = time.time() + 3.0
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
