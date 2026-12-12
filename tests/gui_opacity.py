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
with tempfile.TemporaryDirectory(prefix="niatemu-opacity-") as directory:
    config = Path(directory) / "config.ini"
    config.write_text("opacity=0.5\n")
    env = os.environ.copy()
    env["NIATEMU_CONFIG"] = str(config)
    process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, env=env)
    try:
        deadline = time.time() + 3.0
        window = None
        while time.time() < deadline and window is None:
            found = subprocess.run(["xdotool", "search", "--class", "niatemu"], stdout=subprocess.PIPE,
                                   stderr=subprocess.DEVNULL, text=True, check=False).stdout.split()
            for candidate in found:
                pid = subprocess.run(["xprop", "-id", candidate, "_NET_WM_PID"], stdout=subprocess.PIPE,
                                     stderr=subprocess.DEVNULL, text=True, check=False).stdout
                if str(process.pid) in pid:
                    window = candidate
                    break
            time.sleep(0.05)
        if window is None:
            raise AssertionError("window did not appear")
        deadline = time.time() + 2.0
        value = ""
        while time.time() < deadline:
            result = subprocess.run(["xprop", "-id", window, "_NET_WM_WINDOW_OPACITY"], stdout=subprocess.PIPE,
                                    stderr=subprocess.DEVNULL, text=True, check=False).stdout
            if "=" in result:
                value = result.split("=", 1)[1].strip()
                break
            time.sleep(0.05)
        if value != "2147483647":
            raise AssertionError(f"unexpected opacity property: {value!r}")
    finally:
        process.terminate()
        try:
            process.wait(timeout=1.0)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=1.0)
print("real GUI opacity passed")
