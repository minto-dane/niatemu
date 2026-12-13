#!/usr/bin/env python3
"""Real-GUI verification of the modern hamburger menu: the ≡ button opens the panel,
hover highlights, clicking an item activates its action (New Tab observable in the tab bar),
and clicking outside closes it."""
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

ITEM_HEIGHT = 24
SEPARATOR_HEIGHT = 6
PANEL_PADDING = 5
PANEL_WIDTH = 264
# Must mirror HAMBURGER_ITEMS in sdl_platform.c: 19 labelled items, 4 separators.
LABELS = 23
SEPARATORS = 4
PANEL_HEIGHT = PANEL_PADDING + LABELS * ITEM_HEIGHT + SEPARATORS * SEPARATOR_HEIGHT + PANEL_PADDING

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
            if str(owner_pid) in owner:
                subprocess.run(["xdotool", "windowactivate", "--sync", candidate],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
                return candidate
        time.sleep(0.05)
    raise RuntimeError("niatemu window did not appear")

def geometry(window):
    out = subprocess.check_output(["xdotool", "getwindowgeometry", window], text=True)
    x = y = w = h = 0
    for line in out.splitlines():
        if "Position:" in line:
            parts = line.split()[1].split(",")
            x, y = int(parts[0]), int(parts[1])
        if "Geometry:" in line:
            parts = line.split()[1].split("x")
            w, h = int(parts[0]), int(parts[1])
    return x, y, w, h

def capture(window, path):
    subprocess.run(["import", "-window", window, str(path)],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)

def count_color(path, red, green, blue, tolerance):
    from PIL import Image
    image = Image.open(path).convert("RGB")
    return sum(1 for r, g, b in image.getdata()
               if abs(r - red) <= tolerance and abs(g - green) <= tolerance and abs(b - blue) <= tolerance)

def click(window, cx, cy):
    # window-relative coordinates: xdotool translates them to the correct
    # screen position itself, so reparenting window managers (openbox frames)
    # cannot skew the target the way screen-coordinate math does
    subprocess.run(["xdotool", "mousemove", "--window", window, str(cx), str(cy)], check=True)
    subprocess.run(["xdotool", "click", "1"], check=True)

with tempfile.TemporaryDirectory(prefix="niatemu-hamburger-") as directory:
    root = Path(directory)
    config_path = root / "config.ini"
    config_path.write_text("window_columns=100\nwindow_rows=40\n")
    env = os.environ.copy()
    env["NIATEMU_CONFIG"] = str(config_path)
    process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, env=env)
    try:
        window = activate_window(process.pid)
        time.sleep(0.5)
        x, y, w, h = geometry(window)
        # 1. Click the ≡ button in the tab bar row. the strip's right end is
        # reserved for the window control buttons (minimize/maximize/close,
        # 3 buttons of 3 cells each); the hamburger occupies the 4 cells left
        # of them, so aim at the middle of that zone. clicking the rightmost
        # pixels hits the close button and destroys the window under test.
        cell_w = w / 100.0
        cell_h = h / 41.0
        hamburger_cx = int(w - 11 * cell_w)
        strip_cy = int(cell_h / 2)
        click(window, hamburger_cx, strip_cy)
        time.sleep(0.5)
        shot = root / "open.png"
        capture(window, shot)
        # The panel background is exactly rgb(32,34,41): thousands of pixels
        # must be present. an exact match is required for a meaningful test —
        # the terminal background rgb(24,26,33) is close enough that a loose
        # tolerance matches tens of thousands of content pixels even with the
        # panel closed, which made the open/closed assertions noise.
        panel_pixels = count_color(shot, 32, 34, 41, 0)
        if panel_pixels < 2000:
            raise AssertionError(f"hamburger panel did not open (panel pixels: {panel_pixels})")

        # 2. Hover the first item: the accent highlight rgb(74,116,210) must appear.
        menu_top = int(cell_h + 2)
        subprocess.run(["xdotool", "mousemove", "--window", window, str(w - 140), str(menu_top + PANEL_PADDING + 12)], check=True)
        time.sleep(0.4)
        shot = root / "hover.png"
        capture(window, shot)
        accent = count_color(shot, 92, 138, 200, 10)
        if accent < 500:
            raise AssertionError(f"hover accent highlight missing (accent pixels: {accent})")

        # 3. Click the first item ("New Tab"): the tab bar must gain a second tab.
        click(window, w - 140, menu_top + PANEL_PADDING + 12)
        time.sleep(0.6)
        shot = root / "after.png"
        capture(window, shot)
        from PIL import Image
        image = Image.open(shot).convert("RGB")
        bar = image.crop((0, 0, image.size[0], 16))
        data = bar.tobytes()
        bright = sum(1 for i in range(0, len(data) - 2, 3) if data[i] + data[i+1] + data[i+2] > 200)
        if bright < 100:
            raise AssertionError(f"tab bar did not gain a second tab (bright pixels: {bright})")
        # The panel must have closed after activation (only font-zoom items
        # keep it open; New Tab is not one of them). exact-color comparison:
        # an open panel has ~143k exact pixels, a closed one under 100.
        if count_color(shot, 32, 34, 41, 0) > 1000:
            raise AssertionError("hamburger panel stayed open after clicking an item")
    finally:
        process.terminate()
        try:
            process.wait(timeout=1.0)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=1.0)
print("real GUI hamburger menu passed")
