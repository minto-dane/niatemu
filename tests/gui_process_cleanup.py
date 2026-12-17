#!/usr/bin/env python3
"""Stopping niatemu must take its whole process family down.

Every helper (parser, font broker, image decoder, shells) is either this
process's child or reached through a pipe/socket that closes on exit, so a
closed window has to leave nothing behind. The family is collected before
the close by walking the process tree from the UI pid and by a unique
environment marker; afterwards each recorded pid is checked by identity
(pid + start time), so even a non-dumpable helper cannot hide.
"""
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

os.environ["XDG_CONFIG_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-")
os.environ["XDG_STATE_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-state-")

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gui_xserver import start_private_xserver, stop_private_xserver
_xserver = start_private_xserver()
os.environ["DISPLAY"] = _xserver[0]
import atexit
atexit.register(stop_private_xserver, *_xserver)

application = Path(sys.argv[1]).resolve()
marker = f"NIATEMU_CLEANUP_MARKER_{os.getpid()}"


def wait_window(owner_pid):
    deadline = time.time() + 6.0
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
            if str(owner_pid) in owner:
                return candidate
        time.sleep(0.05)
    raise RuntimeError("niatemu window did not appear")


def process_identity(pid):
    """(pid, start time) for a live process; the start time makes a recycled
    pid distinguishable from the original process."""
    try:
        with open(f"/proc/{pid}/stat") as handle:
            stat = handle.read()
    except OSError:
        return None
    fields = stat[stat.rfind(")") + 2:].split()
    state = fields[0]
    if state == "Z":
        return None
    return int(fields[19])


def has_marker(pid):
    try:
        with open(f"/proc/{pid}/environ", "rb") as handle:
            return marker.encode() in handle.read()
    except OSError:
        return False


def family():
    parents = {}
    for entry in os.listdir("/proc"):
        if not entry.isdigit():
            continue
        pid = int(entry)
        try:
            with open(f"/proc/{pid}/stat") as handle:
                stat = handle.read()
            parents[pid] = int(stat[stat.rfind(")") + 2:].split()[1])
        except OSError:
            continue
    tree = {process.pid}
    changed = True
    while changed:
        changed = False
        for pid, parent in parents.items():
            if parent in tree and pid not in tree:
                tree.add(pid)
                changed = True
    for pid in parents:
        if pid not in tree and has_marker(pid):
            tree.add(pid)
    identities = {}
    for pid in tree:
        identity = process_identity(pid)
        if identity is not None:
            identities[pid] = identity
    return identities


runtime = tempfile.mkdtemp(prefix="niatemu-cleanup-run-")
env = os.environ.copy()
env.update(XDG_RUNTIME_DIR=runtime, NIATEMU_CLEANUP_MARKER=marker)
process = subprocess.Popen([str(application), "/bin/sh"],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env)
try:
    window = wait_window(process.pid)
    time.sleep(0.5)
    # a second session plus output exercise the helpers
    subprocess.run(["xdotool", "key", "--window", window, "ctrl+shift+t"], check=True)
    time.sleep(0.6)
    subprocess.run(["xdotool", "type", "--window", window, "--delay", "6",
                    "seq 1 4000"], check=True)
    subprocess.run(["xdotool", "key", "--window", window, "Return"], check=True)
    time.sleep(0.8)
    before = family()
    if len(before) < 3:
        raise AssertionError(f"expected a process family while running, saw {before}")
    subprocess.run(["xdotool", "windowclose", window], check=True)
    try:
        process.wait(timeout=8)
    except subprocess.TimeoutExpired:
        raise AssertionError("niatemu did not exit after its window closed")
    deadline = time.time() + 5.0
    survivors = {}
    while time.time() < deadline:
        survivors = {pid: identity for pid, identity in before.items()
                     if process_identity(pid) == identity}
        if not survivors:
            break
        time.sleep(0.1)
    if survivors:
        names = {}
        for pid in survivors:
            try:
                with open(f"/proc/{pid}/comm") as handle:
                    names[pid] = handle.read().strip()
            except OSError:
                pass
        raise AssertionError(f"processes left behind after close: {names}")
finally:
    for pid in family():
        try:
            os.kill(pid, 9)
        except OSError:
            pass
    if process.poll() is None:
        process.kill()
        process.wait(timeout=2)
print("closing the window leaves no processes behind")
