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

from PIL import Image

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

def control(arguments):
    subprocess.run([str(Path(__file__).parent.parent / "tools/niatemu-control")] + arguments,
                   check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                   env={**os.environ, "NIATEMU_CONTROL_SOCKET": "attention.sock"})

def capture_bar(window, path):
    subprocess.run(["import", "-window", window, str(path)], check=True, stdout=subprocess.DEVNULL,
                   stderr=subprocess.DEVNULL)
    image = Image.open(path).convert("RGB")
    width, _height = image.size
    return image.crop((0, 0, width, 16)).tobytes()

with tempfile.TemporaryDirectory(prefix="niatemu-attention-") as directory:
    config = Path(directory) / "config.ini"
    config.write_text("remote_control=enabled\n")
    env = os.environ.copy()
    env["NIATEMU_CONFIG"] = str(config)
    env["NIATEMU_CONTROL_SOCKET"] = "attention.sock"
    process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, env=env)
    try:
        window = activate_window(process.pid)
        runtime = env.get("XDG_RUNTIME_DIR")
        socket_path = str((Path(runtime) / "niatemu/attention.sock") if runtime else
                          (Path(f"/tmp/niatemu-{os.getuid()}/attention.sock")))
        deadline = time.time() + 2.0
        while time.time() < deadline and not Path(socket_path).exists():
            time.sleep(0.05)
        control(["new-tab"])
        time.sleep(0.25)
        control(["focus-tab", "0"])
        time.sleep(0.25)
        before = capture_bar(window, Path(directory) / "before.png")
        control(["send-text-tab", "1", "printf '\\007'\n"])
        deadline = time.time() + 2.0
        changed = False
        while time.time() < deadline:
            after = capture_bar(window, Path(directory) / "after.png")
            if after != before:
                changed = True
                break
            time.sleep(0.1)
        if not changed:
            raise AssertionError("inactive tab bell did not change the tab bar attention indicator")
    finally:
        subprocess.run(["xdotool", "keyup", "ctrl", "shift", "alt"], stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL, check=False)
        process.terminate()
        try:
            process.wait(timeout=1.0)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=1.0)
print("real GUI tab attention passed")
