#!/usr/bin/env python3
"""Selection overlay pixels: the highlight must be gone exactly when the
selection is cleared, and must not compound while frames redraw.

The selection highlight is composited on top of cached terminal rows, so a
naive every-frame blend darkens it on each repaint and leaves blue residue
after the selection ends. This test captures the window before selecting,
after selecting, after further frames (cursor blink), and after clearing.
"""
import os
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

# test isolation: each test instance gets its own config/state directory so
# session-restore state cannot leak between tests and multiply windows
os.environ["XDG_CONFIG_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-")
os.environ["XDG_STATE_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-state-")

# isolation: private Xvfb so overlapping windows/focus from other tests cannot
# steal clicks; see gui_xserver.py
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gui_xserver import start_private_xserver, stop_private_xserver
_xserver = start_private_xserver()
os.environ["DISPLAY"] = _xserver[0]
import atexit
atexit.register(stop_private_xserver, *_xserver)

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


def capture(window):
    raw = subprocess.run(["xwd", "-id", window, "-silent"],
                         stdout=subprocess.PIPE, check=True).stdout
    # 25 big-endian CARD32 fields, then the window name (already counted in
    # header_size), then ncolors color entries, then the raw image
    header = struct.unpack(">25I", raw[:100])
    width, height = header[4], header[5]
    bits_per_pixel, bytes_per_line = header[8], header[12]
    ncolors = header[19]
    offset = header[0] + ncolors * 12
    bytes_per_pixel = bits_per_pixel // 8
    rows = []
    for y in range(height):
        base = offset + y * bytes_per_line
        rows.append(raw[base:base + width * bytes_per_pixel])
    return width, height, bytes_per_pixel, rows


def region_differences(left, right, x0, y0, x1, y1):
    lw, lh, lbpp, lrows = left
    rw, rh, rbpp, rrows = right
    if (lw, lh, lbpp) != (rw, rh, rbpp):
        raise AssertionError("capture geometry changed")
    x1 = min(x1, lw)
    y1 = min(y1, lh)
    differences = 0
    for y in range(y0, y1):
        lrow = lrows[y]
        rrow = rrows[y]
        for x in range(x0, x1):
            start = x * lbpp
            if lrow[start:start + lbpp] != rrow[start:start + lbpp]:
                differences += 1
    return differences


temporary = tempfile.TemporaryDirectory(prefix="niatemu-selectconfig-")
config = Path(temporary.name) / "config.ini"
config.write_text("copy_on_select=disabled\nfont_size=12\n")
env = os.environ.copy()
env["NIATEMU_CONFIG"] = str(config)
process = subprocess.Popen([str(application), "/bin/sh"],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env)
try:
    window = activate_window(process.pid)
    type_command(window, "seq 1 40")
    time.sleep(0.6)
    before = capture(window)
    # drag-select a rectangle across several output lines
    subprocess.run(["xdotool", "mousemove", "--window", window, "40", "60"], check=True)
    subprocess.run(["xdotool", "mousedown", "1"], check=True)
    for step in range(1, 7):
        subprocess.run(["xdotool", "mousemove", "--window", window,
                        str(40 + step * 50), str(60 + step * 25)], check=True)
        time.sleep(0.03)
    subprocess.run(["xdotool", "mouseup", "1"], check=True)
    time.sleep(0.4)
    selected = capture(window)
    highlighted = region_differences(before, selected, 40, 60, 340, 210)
    if highlighted < 50:
        raise AssertionError(f"selection highlight not visible ({highlighted} pixels)")
    # frames continue (cursor blink): an every-frame blend would darken the
    # highlight on each repaint instead of leaving it stable
    time.sleep(1.6)
    settled = capture(window)
    accumulated = region_differences(selected, settled, 40, 60, 340, 210)
    if accumulated != 0:
        raise AssertionError(f"selection highlight compounded over {accumulated} pixels")
    # clicking elsewhere clears the selection; the region must return to the
    # exact pre-selection pixels, with no residue left behind
    win_w, win_h = before[0], before[1]
    click_x = min(900, win_w - 60)
    click_y = min(500, win_h - 60)
    subprocess.run(["xdotool", "mousemove", "--window", window, str(click_x), str(click_y)], check=True)
    subprocess.run(["xdotool", "click", "1"], check=True)
    time.sleep(0.5)
    cleared = capture(window)
    residue = region_differences(before, cleared, 40, 60, 340, 210)
    if residue != 0:
        raise AssertionError(f"{residue} selection residue pixels after clearing")
finally:
    process.terminate()
    try:
        process.wait(timeout=1.0)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=1.0)
temporary.cleanup()
print("selection overlay leaves no residue and does not compound")
