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
# runtime dir isolation: the control socket lives in XDG_RUNTIME_DIR/niatemu
# (falling back to the shared /tmp/niatemu-<uid>), and a stale socket from a
# killed instance makes control commands silently reach the wrong process
_runtime = tempfile.mkdtemp(prefix="niatemu-test-runtime-")
os.chmod(_runtime, 0o700)
os.environ["XDG_RUNTIME_DIR"] = _runtime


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

def control(arguments, socket_name):
    subprocess.run([str(Path(__file__).parent.parent / "tools/niatemu-control")] + arguments,
                   check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                   env={**os.environ, "NIATEMU_CONTROL_SOCKET": socket_name})

def write_command(window, text):
    subprocess.run(["xdotool", "type", "--window", window, "--delay", "8", text], check=True)
    subprocess.run(["xdotool", "key", "--window", window, "Return"], check=True)

def wait_size(path):
    deadline = time.time() + 2.0
    while time.time() < deadline:
        if path.exists() and path.read_text().strip():
            rows, columns = [int(part) for part in path.read_text().split()]
            return rows, columns
        time.sleep(0.05)
    raise AssertionError(f"stty size output did not appear for {path}")

def probe_until_ready(window, path):
    deadline = time.time() + 5.0
    while time.time() < deadline and not path.exists():
        write_command(window, f"echo ready > {path}")
        time.sleep(0.4)
    if not path.exists():
        raise AssertionError(f"shell did not become ready for {path}")

with tempfile.TemporaryDirectory(prefix="niatemu-split-") as directory:
    root = Path(directory)
    socket_name = "split.sock"
    config = root / "config.ini"
    config.write_text("remote_control=enabled\n")
    env = os.environ.copy()
    env["NIATEMU_CONFIG"] = str(config)
    env["NIATEMU_CONTROL_SOCKET"] = socket_name
    process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL,
                               stderr=open("/tmp/splitstderr.log", "w"), env=env)
    try:
        window = activate_window(process.pid)
        runtime = env.get("XDG_RUNTIME_DIR")
        socket_path = str((Path(runtime) / "niatemu" / socket_name) if runtime else
                          Path(f"/tmp/niatemu-{os.getuid()}/{socket_name}"))
        deadline = time.time() + 2.0
        while time.time() < deadline and not Path(socket_path).exists():
            time.sleep(0.05)
        probe_until_ready(window, root / "probe")
        write_command(window, f"stty size > {root/'full'}")
        full_rows, full_columns = wait_size(root / "full")

        control(["split-right"], socket_name)
        time.sleep(0.4)
        probe_until_ready(window, root / "prober")
        write_command(window, f"stty size > {root/'right'}")
        right_rows, right_columns = wait_size(root / "right")
        if right_columns >= full_columns:
            raise AssertionError(f"split right did not shrink pane columns: full={full_columns}, right={right_columns}")
        if abs(right_columns - (full_columns - right_columns)) > 2:
            raise AssertionError(f"split columns not balanced: full={full_columns}, right={right_columns}")

        control(["focus-next-pane"], socket_name)
        time.sleep(0.4)
        print("focus-next sent, typing to left", flush=True)
        write_command(window, f"stty size > {root/'left'}")
        left_rows, left_columns = wait_size(root / "left")
        if abs(left_columns - right_columns) > 2:
            raise AssertionError(f"focus-next-pane did not reach sibling pane: left={left_columns}, right={right_columns}")

        control(["split-down"], socket_name)
        time.sleep(0.4)
        probe_until_ready(window, root / "probeb")
        write_command(window, f"stty size > {root/'bottom'}")
        bottom_rows, bottom_columns = wait_size(root / "bottom")
        if bottom_rows >= full_rows:
            raise AssertionError(f"split down did not shrink pane rows: full={full_rows}, bottom={bottom_rows}")

        control(["close-tab"], socket_name)
        time.sleep(0.4)
        control(["close-tab"], socket_name)
        time.sleep(0.4)
        probe_until_ready(window, root / "finalprobe")
        write_command(window, f"stty size > {root/'final'}")
        final_rows, final_columns = wait_size(root / "final")
        if final_columns != full_columns or final_rows != full_rows:
            raise AssertionError(f"closing panes did not restore full geometry: full={full_rows}x{full_columns}, final={final_rows}x{final_columns}")
    finally:
        subprocess.run(["xdotool", "keyup", "ctrl", "shift", "alt"], stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL, check=False)
        process.terminate()
        try:
            process.wait(timeout=1.0)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=1.0)
print("real GUI split panes passed")
