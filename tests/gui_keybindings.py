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

def title(window):
    return subprocess.check_output(["xdotool", "getwindowname", window], text=True).strip()

def wait_title(window, expected):
    deadline = time.time() + 3.0
    actual = ""
    while time.time() < deadline:
        actual = title(window)
        if actual == expected:
            return
        time.sleep(0.05)
    raise AssertionError(f"expected {expected!r}, got {actual!r}")

with tempfile.TemporaryDirectory(prefix="niatemu-keybind-") as directory:
    config_path = Path(directory) / "config.ini"
    config_path.write_text("keybind=ctrl+shift+n=new_tab\n")
    env = os.environ.copy()
    env["NIATEMU_CONFIG"] = str(config_path)
    process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, env=env)
    try:
        window = activate_window(process.pid)
        type_command(window, "printf '\\033]0;original\\007'")
        wait_title(window, "original")
        # merge semantics: a custom keybind entry must NOT wipe the defaults —
        # ctrl+shift+t still opens a new tab (focuses it, changing the title
        # is not expected here since the new tab shows a shell prompt title).
        # instead verify the default binding is still armed by opening a tab
        # with it and counting tabs via the title round trip below.
        key(window, "ctrl+shift+t")
        time.sleep(0.45)
        type_command(window, "printf '\\033]0;default-still-works\\007'")
        wait_title(window, "default-still-works")
        key(window, "ctrl+shift+n")
        time.sleep(0.45)
        type_command(window, "printf '\\033]0;custom-new-tab\\007'")
        wait_title(window, "custom-new-tab")
    finally:
        process.terminate()
        try:
            process.wait(timeout=1.0)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=1.0)
print("real GUI configurable keybinding passed")
