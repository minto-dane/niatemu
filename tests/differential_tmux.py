#!/usr/bin/env python3
"""Differential smoke tests against tmux's terminal-state implementation.

The assertions compare observable final cells, cursor position, and ordinary
scrollback count. tmux is an oracle, not the specification; cases are chosen
where xterm-compatible behavior is unambiguous.
"""

import fcntl
import os
import pty
import re
import select
import shutil
import struct
import termios
import subprocess
import sys
import tempfile
import time
from pathlib import Path

COLS = 20
ROWS = 5

CASES = {
    "basic_position_erase": (
        b"hello\r\nworld\x1b[2;5HXX\x1b[1KZ", True),
    "insert_delete_chars": (
        b"abcdef\x1b[2;2H\x1b[2@XY\x1b[2PZZ", True),
    "insert_delete_lines": (
        b"1\r\n2\r\n3\r\n4\x1b[1;1H\x1b[LX\x1b[MY", True),
    "scroll_region": (
        b"1\r\n2\r\n3\r\n4\r\n5\x1b[2;4r\x1b[4;1H\x1b[S\x1b[2;1HX", False),
    "origin_mode": (
        b"\x1b[2;4r\x1b[?6h\x1b[1;1HA\x1b[2;2HB\x1b[?6l\x1b[1;1HC", True),
    "wrap_and_scrollback": (
        b"".join(str(i).encode() + b"\r\n" for i in range(8)) + b"end", True),
    "alternate_screen": (
        b"normal\x1b[?1049halt\x1b[?1049lback", True),
    "save_restore_cursor": (
        b"abc\x1b[s\x1b[3;3HX\x1b[uZ", True),
}


def run(command, **kwargs):
    return subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False, **kwargs)


def normalized(lines):
    return [line.rstrip() for line in lines]


def capture_vttest_cursor_border():
    if shutil.which("vttest") is None:
        return None
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 80, 0, 0))
    process = subprocess.Popen(
        ["vttest"], stdin=slave, stdout=slave, stderr=slave, close_fds=True,
    )
    os.close(slave)
    os.set_blocking(master, False)
    capture = bytearray()
    answered = False

    def pump(duration):
        nonlocal answered
        deadline = time.monotonic() + duration
        while time.monotonic() < deadline:
            ready, _, _ = select.select([master], [], [], max(0, deadline - time.monotonic()))
            if not ready:
                return
            try:
                chunk = os.read(master, 4096)
            except OSError:
                return
            if not chunk:
                return
            capture.extend(chunk)
            if not answered and b"\x1b[0c" in capture:
                os.write(master, b"\x1b[?1;2c")
                answered = True

    deadline = time.monotonic() + 3.0
    while b"Enter choice number" not in capture and time.monotonic() < deadline:
        pump(0.2)
    if b"Enter choice number" not in capture:
        process.kill()
        process.wait()
        os.close(master)
        return None
    os.write(master, b"1\n")
    deadline = time.monotonic() + 5.0
    while b"Push <RETURN>" not in capture and time.monotonic() < deadline:
        pump(0.2)
    process.kill()
    process.wait()
    os.close(master)
    if b"Push <RETURN>" not in capture:
        return None
    payload = bytes(capture)
    if payload.startswith(b"\x1b[0c"):
        payload = payload[len(b"\x1b[0c"):]
    return payload


def main():
    root = Path(__file__).resolve().parent.parent
    candidates = []
    if len(sys.argv) > 1:
        candidates.append(Path(sys.argv[1]))
    candidates.append(root / "build" / "term-transcript")
    candidates.append(root / "term-transcript")
    transcript = None
    for candidate in candidates:
        if candidate.exists():
            # resolve to absolute: a bare relative path passes the exists()
            # check against the process cwd but then fails exec, because
            # execvp only searches PATH for slash-less program names
            transcript = candidate.resolve()
            break
    if transcript is None:
        print("term-transcript is not built", file=sys.stderr)
        return 2

    failures = []
    with tempfile.TemporaryDirectory(prefix="niatemu-tmux-diff-") as temporary:
        temp = Path(temporary)
        socket = f"niatemu-diff-{os.getpid()}"
        for name, (payload, check_history) in CASES.items():
            input_path = temp / f"{name}.input"
            ready_path = temp / f"{name}.ready"
            input_path.write_bytes(payload)
            niatemu_result = run([str(transcript), str(COLS), str(ROWS)], input=payload)
            if niatemu_result.returncode != 0:
                failures.append(f"{name}: term-transcript exited {niatemu_result.returncode}")
                continue
            niatemu_lines = niatemu_result.stdout.decode("utf-8", "replace").splitlines()
            niatemu_grid = normalized(niatemu_lines[:ROWS])
            meta = re.fullmatch(
                r"cursor row=(\d+) column=(\d+) scrollback=(\d+)",
                niatemu_lines[ROWS] if len(niatemu_lines) > ROWS else "",
            )
            if meta is None:
                failures.append(f"{name}: missing transcript metadata")
                continue

            command = f"cat {input_path}; touch {ready_path}; sleep 5"
            run(["tmux", "-L", socket, "kill-server"])
            created = run([
                "tmux", "-L", socket, "new-session", "-d", "-x", str(COLS), "-y", str(ROWS),
                "-s", "diff", f"sh -c '{command}'",
            ])
            if created.returncode != 0:
                failures.append(f"{name}: unable to start tmux: {created.stderr.decode(errors='replace')}")
                continue
            deadline = time.monotonic() + 2.0
            while not ready_path.exists() and time.monotonic() < deadline:
                time.sleep(0.01)
            time.sleep(0.05)
            captured = run(["tmux", "-L", socket, "capture-pane", "-p", "-t", "diff"])
            tmux_meta = run([
                "tmux", "-L", socket, "display-message", "-p", "-t", "diff",
                "#{cursor_x} #{cursor_y} #{history_size}",
            ])
            run(["tmux", "-L", socket, "kill-server"])

            tmux_grid = normalized(captured.stdout.decode("utf-8", "replace").splitlines()[:ROWS])
            tmux_grid += [""] * (ROWS - len(tmux_grid))
            niatemu_grid += [""] * (ROWS - len(niatemu_grid))
            if niatemu_grid != tmux_grid:
                failures.append(f"{name}: grid niatemu={niatemu_grid!r} tmux={tmux_grid!r}")
                continue
            fields = tmux_meta.stdout.decode().split()
            if len(fields) != 3:
                failures.append(f"{name}: missing tmux metadata")
                continue
            niatemu_cursor = (int(meta.group(2)), int(meta.group(1)))
            tmux_cursor = (int(fields[0]), int(fields[1]))
            if niatemu_cursor != tmux_cursor:
                failures.append(f"{name}: cursor niatemu={niatemu_cursor} tmux={tmux_cursor}")
                continue
            if check_history and int(meta.group(3)) != int(fields[2]):
                failures.append(
                    f"{name}: scrollback niatemu={meta.group(3)} tmux={fields[2]}"
                )


        vttest_payload = capture_vttest_cursor_border()
        if vttest_payload is not None:
            cols = 80
            rows = 24
            input_path = temp / "vttest-cursor-border.input"
            ready_path = temp / "vttest-cursor-border.ready"
            input_path.write_bytes(vttest_payload)
            niatemu_result = run([str(transcript), str(cols), str(rows)], input=vttest_payload)
            niatemu_lines = niatemu_result.stdout.decode("utf-8", "replace").splitlines()
            niatemu_grid = normalized(niatemu_lines[:rows])
            meta = re.fullmatch(
                r"cursor row=(\d+) column=(\d+) scrollback=(\d+)",
                niatemu_lines[rows] if len(niatemu_lines) > rows else "",
            )
            command = f"cat {input_path}; touch {ready_path}; sleep 5"
            run(["tmux", "-L", socket, "kill-server"])
            created = run([
                "tmux", "-L", socket, "new-session", "-d", "-x", str(cols), "-y", str(rows),
                "-s", "diff", f"sh -c '{command}'",
            ])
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
            tmux_grid = normalized(captured.stdout.decode("utf-8", "replace").splitlines()[:rows])
            tmux_grid += [""] * (rows - len(tmux_grid))
            niatemu_grid += [""] * (rows - len(niatemu_grid))
            if niatemu_result.returncode != 0 or meta is None or created.returncode != 0:
                failures.append("vttest cursor border: harness failed")
            elif niatemu_grid != tmux_grid:
                failures.append("vttest cursor border: visible grid differs")
            else:
                fields = tmux_meta.stdout.decode().split()
                niatemu_cursor = (int(meta.group(2)), int(meta.group(1)))
                if len(fields) != 2 or niatemu_cursor != (int(fields[0]), int(fields[1])):
                    failures.append("vttest cursor border: cursor differs")

    if failures:
        for failure in failures:
            print(failure, file=sys.stderr)
        return 1
    vttest_count = 1 if "vttest_payload" in locals() and vttest_payload is not None else 0
    print(f"tmux differential cases passed: {len(CASES) + vttest_count}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
