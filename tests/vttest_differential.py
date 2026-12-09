#!/usr/bin/env python3
"""Differential smoke test using a real vttest cursor-movement transcript.

vttest is driven in a child PTY just far enough to render its first cursor-movement
screen.  The initial device-attributes query is removed because a nested terminal
would answer it as input to cat; it is not application output.  The remaining byte
stream is replayed into aegis-term and tmux and their observable final screens and
cursor positions are compared.
"""

import fcntl
import os
from pathlib import Path
import pty
import re
import select
import shutil
import struct
import subprocess
import sys
import tempfile
import termios
import time

COLS = 80
ROWS = 24


def run(command, **kwargs):
    return subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False, **kwargs)


def read_until(fd, buffer, marker, timeout):
    deadline = time.monotonic() + timeout
    while marker not in buffer and time.monotonic() < deadline:
        ready, _, _ = select.select([fd], [], [], max(0, deadline - time.monotonic()))
        if not ready:
            break
        try:
            chunk = os.read(fd, 4096)
        except OSError:
            break
        if not chunk:
            break
        buffer += chunk
    return buffer


def capture_vttest_cursor_screen():
    if shutil.which("vttest") is None:
        return None
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", ROWS, COLS, 0, 0))
    process = subprocess.Popen(["vttest"], stdin=slave, stdout=slave, stderr=slave, close_fds=True)
    os.close(slave)
    os.set_blocking(master, False)
    try:
        output = read_until(master, b"", b"\x1b[0c", 2.0)
        if not output.endswith(b"\x1b[0c") and b"\x1b[0c" not in output:
            return None
        os.write(master, b"\x1b[?1;2c")
        output = read_until(master, output, b"Enter choice number", 3.0)
        if b"Enter choice number" not in output:
            return None
        os.write(master, b"1\n")
        output = read_until(master, output, b"Push <RETURN>", 5.0)
        if b"Push <RETURN>" not in output:
            return None
        if output.startswith(b"\x1b[0c"):
            output = output[len(b"\x1b[0c"):]
        return output
    finally:
        process.kill()
        try:
            process.wait(timeout=1)
        except subprocess.TimeoutExpired:
            pass
        os.close(master)


def normalized(lines):
    return [line.rstrip() for line in lines]


def main():
    root = Path(__file__).resolve().parent.parent
    transcript = root / "build" / "term-transcript"
    if not transcript.exists():
        transcript = root / "term-transcript"
    payload = capture_vttest_cursor_screen()
    if payload is None:
        print("vttest is unavailable or did not reach its cursor screen", file=sys.stderr)
        return 77

    aegis_result = run([str(transcript), str(COLS), str(ROWS)], input=payload)
    if aegis_result.returncode != 0:
        print(f"term-transcript exited {aegis_result.returncode}", file=sys.stderr)
        return 1
    aegis_lines = aegis_result.stdout.decode("utf-8", "replace").splitlines()
    aegis_grid = normalized(aegis_lines[:ROWS])
    meta = re.fullmatch(
        r"cursor row=(\d+) column=(\d+) scrollback=(\d+)",
        aegis_lines[ROWS] if len(aegis_lines) > ROWS else "",
    )
    if meta is None:
        print("missing aegis transcript metadata", file=sys.stderr)
        return 1

    failures = []
    with tempfile.TemporaryDirectory(prefix="aegis-vttest-diff-") as temporary:
        temp = Path(temporary)
        input_path = temp / "vttest.input"
        ready_path = temp / "ready"
        input_path.write_bytes(payload)
        socket = f"aegis-vttest-{os.getpid()}"
        run(["tmux", "-L", socket, "kill-server"])
        created = run([
            "tmux", "-L", socket, "new-session", "-d", "-x", str(COLS), "-y", str(ROWS),
            "-s", "diff", f"sh -c 'cat {input_path}; touch {ready_path}; sleep 5'",
        ])
        if created.returncode != 0:
            print(f"unable to start tmux: {created.stderr.decode(errors='replace')}", file=sys.stderr)
            return 1
        deadline = time.monotonic() + 2.0
        while not ready_path.exists() and time.monotonic() < deadline:
            time.sleep(0.01)
        time.sleep(0.05)
        captured = run(["tmux", "-L", socket, "capture-pane", "-p", "-t", "diff"])
        tmux_meta = run([
            "tmux", "-L", socket, "display-message", "-p", "-t", "diff",
            "#{cursor_x} #{cursor_y}",
        ])
        run(["tmux", "-L", socket, "kill-server"])

    tmux_grid = normalized(captured.stdout.decode("utf-8", "replace").splitlines()[:ROWS])
    tmux_grid += [""] * (ROWS - len(tmux_grid))
    aegis_grid += [""] * (ROWS - len(aegis_grid))
    if aegis_grid != tmux_grid:
        for row, (aegis, tmux) in enumerate(zip(aegis_grid, tmux_grid)):
            if aegis != tmux:
                failures.append(f"row {row}: aegis={aegis!r} tmux={tmux!r}")
    fields = tmux_meta.stdout.decode().split()
    if len(fields) != 2:
        failures.append("missing tmux cursor metadata")
    else:
        aegis_cursor = (int(meta.group(2)), int(meta.group(1)))
        tmux_cursor = (int(fields[0]), int(fields[1]))
        if aegis_cursor != tmux_cursor:
            failures.append(f"cursor aegis={aegis_cursor} tmux={tmux_cursor}")

    if failures:
        for failure in failures:
            print(failure, file=sys.stderr)
        return 1
    print("vttest cursor-movement transcript matches tmux")
    return 0


if __name__ == "__main__":
    sys.exit(main())
