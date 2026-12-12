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
        found = subprocess.run(["xdotool", "search", "--class", "niatemu"], stdout=subprocess.PIPE,
                               stderr=subprocess.DEVNULL, text=True, check=False).stdout.split()
        for candidate in found:
            owner = subprocess.run(["xprop", "-id", candidate, "_NET_WM_PID"], stdout=subprocess.PIPE,
                                   stderr=subprocess.DEVNULL, text=True, check=False).stdout
            if str(owner_pid) in owner:
                subprocess.run(["wmctrl", "-i", "-a", hex(int(candidate))], stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, check=False)
                if subprocess.run(["xdotool", "windowactivate", "--sync", candidate], stdout=subprocess.DEVNULL,
                                  stderr=subprocess.DEVNULL, check=False).returncode == 0:
                    return candidate
        time.sleep(0.05)
    raise RuntimeError("niatemu window did not appear")

with tempfile.TemporaryDirectory(prefix="niatemu-pager-") as directory:
    export = Path(directory) / "scrollback.txt"
    config = Path(directory) / "config.ini"
    config.write_text(f"scrollback_export_file={export}\n")
    env = os.environ.copy()
    env["NIATEMU_CONFIG"] = str(config)
    process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, env=env)
    try:
        window = activate_window(process.pid)
        subprocess.run(["xdotool", "type", "--window", window, "--delay", "10", "echo pager-marker-321"], check=True)
        subprocess.run(["xdotool", "key", "--window", window, "Return"], check=True)
        time.sleep(0.25)
        subprocess.run(["xdotool", "key", "--window", window, "ctrl+shift+p"], check=True)
        deadline = time.time() + 3.0
        pager_lines = []
        while time.time() < deadline:
            pgrep = subprocess.run(["pgrep", "-af", "less"], stdout=subprocess.PIPE,
                                   stderr=subprocess.DEVNULL, text=True, check=False).stdout
            pager_lines = [line for line in pgrep.splitlines() if str(export) in line]
            if pager_lines:
                break
            time.sleep(0.05)
        if not pager_lines:
            raise AssertionError(f"scrollback pager process did not appear: {pgrep!r}")
        if b"pager-marker-321" not in export.read_bytes():
            raise AssertionError("pager export missing marker")
    finally:
        subprocess.run(["xdotool", "keyup", "ctrl", "shift", "alt"], stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL, check=False)
        process.terminate()
        try:
            process.wait(timeout=1.0)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=1.0)
print("real GUI scrollback pager passed")
