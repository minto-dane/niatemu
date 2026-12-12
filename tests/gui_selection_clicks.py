#!/usr/bin/env python3
import os
import subprocess
import sys
import time
import tempfile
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

temporary = tempfile.TemporaryDirectory(prefix="niatemu-selectconfig-")
config = Path(temporary.name) / "config.ini"
config.write_text("copy_on_select=enabled\nfont_size=12\n")
env = os.environ.copy()
env["NIATEMU_CONFIG"] = str(config)
process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env)
try:
    window = activate_window(process.pid)
    type_command(window, "echo aa double-click-token zz")
    time.sleep(0.35)
    subprocess.run(["xdotool", "mousemove", "--window", window, "100", "42"], check=True)
    subprocess.run(["xdotool", "click", "--repeat", "2", "--delay", "60", "1"], check=True)
    time.sleep(0.25)
    copied = subprocess.run(["xsel", "--primary", "--output"], stdout=subprocess.PIPE,
                            stderr=subprocess.DEVNULL, check=False).stdout
    if copied != b"double-click-token":
        raise AssertionError(f"double-click word selection: {copied!r}")
    clipboard = subprocess.run(["xsel", "--clipboard", "--output"], stdout=subprocess.PIPE,
                               stderr=subprocess.DEVNULL, check=False).stdout
    if clipboard != b"double-click-token":
        raise AssertionError(f"copy-on-select clipboard: {clipboard!r}")
    subprocess.run(["xdotool", "click", "--repeat", "3", "--delay", "45", "1"], check=True)
    time.sleep(0.25)
    copied = subprocess.run(["xsel", "--primary", "--output"], stdout=subprocess.PIPE,
                            stderr=subprocess.DEVNULL, check=False).stdout
    if b"aa double-click-token zz" not in copied:
        raise AssertionError(f"triple-click line selection: {copied!r}")
finally:
    process.terminate()
    try:
        process.wait(timeout=1.0)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=1.0)
temporary.cleanup()
print("real GUI double-click selection passed")
