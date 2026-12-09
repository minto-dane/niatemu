#!/usr/bin/env python3
"""Differential smoke tests against tmux's terminal-state implementation.

The assertions compare observable final cells, cursor position, and ordinary
scrollback count. tmux is an oracle, not the specification; cases are chosen
where xterm-compatible behavior is unambiguous.
"""

import os
import re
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


def main():
    root = Path(__file__).resolve().parent.parent
    transcript = root / "build" / "term-transcript"
    if not transcript.exists():
        transcript = root / "term-transcript"
    if not transcript.exists():
        print("term-transcript is not built", file=sys.stderr)
        return 2

    failures = []
    with tempfile.TemporaryDirectory(prefix="aegis-tmux-diff-") as temporary:
        temp = Path(temporary)
        socket = f"aegis-diff-{os.getpid()}"
        for name, (payload, check_history) in CASES.items():
            input_path = temp / f"{name}.input"
            ready_path = temp / f"{name}.ready"
            input_path.write_bytes(payload)
            aegis_result = run([str(transcript), str(COLS), str(ROWS)], input=payload)
            if aegis_result.returncode != 0:
                failures.append(f"{name}: term-transcript exited {aegis_result.returncode}")
                continue
            aegis_lines = aegis_result.stdout.decode("utf-8", "replace").splitlines()
            aegis_grid = normalized(aegis_lines[:ROWS])
            meta = re.fullmatch(
                r"cursor row=(\d+) column=(\d+) scrollback=(\d+)",
                aegis_lines[ROWS] if len(aegis_lines) > ROWS else "",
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
            aegis_grid += [""] * (ROWS - len(aegis_grid))
            if aegis_grid != tmux_grid:
                failures.append(f"{name}: grid aegis={aegis_grid!r} tmux={tmux_grid!r}")
                continue
            fields = tmux_meta.stdout.decode().split()
            if len(fields) != 3:
                failures.append(f"{name}: missing tmux metadata")
                continue
            aegis_cursor = (int(meta.group(2)), int(meta.group(1)))
            tmux_cursor = (int(fields[0]), int(fields[1]))
            if aegis_cursor != tmux_cursor:
                failures.append(f"{name}: cursor aegis={aegis_cursor} tmux={tmux_cursor}")
                continue
            if check_history and int(meta.group(3)) != int(fields[2]):
                failures.append(
                    f"{name}: scrollback aegis={meta.group(3)} tmux={fields[2]}"
                )

    if failures:
        for failure in failures:
            print(failure, file=sys.stderr)
        return 1
    print(f"tmux differential cases passed: {len(CASES)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
