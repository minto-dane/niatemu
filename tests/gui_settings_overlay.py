#!/usr/bin/env python3
"""Real-GUI verification of the settings overlay: it must open on its keybinding,
navigate entries, apply changes live (theme colors reach the framebuffer), and close."""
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


def capture(window, path):
    subprocess.run(["import", "-window", window, str(path)],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)


def count_color(path, red, green, blue, tolerance, region=None):
    """Count matching pixels. `region` (x0, y0, x1, y1) restricts the scan area so that
    sparse antialiasing noise elsewhere cannot masquerade as overlay fill."""
    from PIL import Image
    image = Image.open(path).convert("RGB")
    if region is not None:
        image = image.crop(region)
    return sum(1 for r, g, b in image.getdata()
               if abs(r - red) <= tolerance and abs(g - green) <= tolerance and abs(b - blue) <= tolerance)


def overlay_region(path):
    """The settings box is centered: 44 cells wide, 12 rows tall. Scan a slightly
    smaller central area so only solid fill pixels count."""
    from PIL import Image
    image = Image.open(path)
    w, h = image.size
    return (int(w / 2 - 180), int(h / 2 - 100), int(w / 2 + 180), int(h / 2 + 100))


with tempfile.TemporaryDirectory(prefix="niatemu-settings-") as directory:
    root = Path(directory)
    config_path = root / "config.ini"
    config_path.write_text("keybind=ctrl+shift+i=settings\n")
    env = os.environ.copy()
    env["NIATEMU_CONFIG"] = str(config_path)
    process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, env=env)
    try:
        window = activate_window(process.pid)
        time.sleep(0.4)

        # 1. The overlay must appear when the settings binding fires.
        key(window, "ctrl+shift+i")
        time.sleep(0.6)
        shot = root / "open.png"
        capture(window, shot)
        # The settings box color derives from the theme background (lightened by 14).
        box_pixels = count_color(shot, 38, 40, 47, 6, overlay_region(shot))
        if box_pixels < 2000:
            raise AssertionError(f"settings overlay did not appear (box pixels: {box_pixels})")

        # 2. Navigation + live change: move to the theme entry (index 3) and cycle it forward.
        #    The first bundled theme is solarized-dark with background rgb(0,43,54); the terminal
        #    framebuffer must actually pick it up.
        for _ in range(3):
            key(window, "Down")
            time.sleep(0.1)
        key(window, "Right")
        time.sleep(0.8)
        shot = root / "themed.png"
        capture(window, shot)
        solarized = count_color(shot, 0, 43, 54, 6)
        if solarized < 500:
            raise AssertionError(f"theme change did not reach the framebuffer (solarized pixels: {solarized})")

        # 3. Escape must close the overlay: the settings box color must disappear while
        #    the themed background remains.
        key(window, "Escape")
        time.sleep(0.6)
        shot = root / "closed.png"
        capture(window, shot)
        box_after = count_color(shot, 14, 57, 68, 6, overlay_region(shot))
        if box_after > 500:
            raise AssertionError(f"settings overlay did not close (box pixels: {box_after})")
        if count_color(shot, 0, 43, 54, 6) < 500:
            raise AssertionError("theme color vanished after closing the overlay")
    finally:
        process.terminate()
        try:
            process.wait(timeout=1.0)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=1.0)
print("real GUI settings overlay passed")
