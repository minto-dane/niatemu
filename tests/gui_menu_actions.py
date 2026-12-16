#!/usr/bin/env python3
"""Real-GUI regression coverage for hamburger-menu actions without default
keybindings: View Crash Log must open a responsive shell tab, and Erase All
Data must require the [y/N] confirmation before removing crash logs/session."""
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

os.environ["XDG_CONFIG_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-")
os.environ["XDG_STATE_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-state-")

import sys as _xsys
import os as _xos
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
# Mirrors HAMBURGER_ITEMS in sdl_platform.c.
ITEM_IS_SEPARATOR = [False] * 25
for _index in (7, 11, 16, 20, 22):
    ITEM_IS_SEPARATOR[_index] = True


def item_center_y(index):
    y = PANEL_PADDING
    for item in range(index):
        y += SEPARATOR_HEIGHT if ITEM_IS_SEPARATOR[item] else ITEM_HEIGHT
    return y + ITEM_HEIGHT // 2


VIEW_CRASH_LOG = 23
ERASE_ALL_DATA = 24


def activate_window(owner_pid):
    deadline = time.time() + 5.0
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
    out = subprocess.check_output(["xdotool", "getwindowgeometry", "--shell", window], text=True)
    values = {}
    for line in out.splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            values[key] = int(value)
    return values["WIDTH"], values["HEIGHT"]


def click(window, cx, cy):
    subprocess.run(["xdotool", "mousemove", "--window", window, str(int(cx)), str(int(cy))], check=True)
    subprocess.run(["xdotool", "click", "1"], check=True)


def key(*keys):
    subprocess.run(["xdotool", "key", *keys], check=True)


with tempfile.TemporaryDirectory(prefix="niatemu-menu-actions-") as directory:
    root = Path(directory)
    config_path = root / "config.ini"
    config_path.write_text("window_columns=100\nwindow_rows=40\n")
    state_root = Path(os.environ["XDG_STATE_HOME"])
    crash_dir = state_root / "niatemu" / "crashes"
    crash_dir.mkdir(parents=True, exist_ok=True)
    crash_file = crash_dir / "last-crash.log"
    crash_file.write_text("CRASH-MARKER\n")
    session_file = state_root / "niatemu" / "session"
    session_file.write_text("session-data\n")
    env = os.environ.copy()
    env["NIATEMU_CONFIG"] = str(config_path)
    process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, env=env)
    try:
        window = activate_window(process.pid)
        time.sleep(0.6)
        width, height = geometry(window)
        cell_w = width / 100.0
        cell_h = height / 41.0
        hamburger_cx = int(width - 11 * cell_w)
        strip_cy = int(cell_h / 2)
        menu_top = int(1.5 * cell_h + 2)

        def open_menu():
            click(window, hamburger_cx, strip_cy)
            time.sleep(0.35)

        def click_item(index):
            click(window, width - 140, menu_top + item_center_y(index))
            time.sleep(0.45)

        # View Crash Log has no default keybinding; clicking it must still
        # dispatch the action and open a responsive shell tab.
        open_menu()
        click_item(VIEW_CRASH_LOG)
        timeout = time.time() + 4.0
        while time.time() < timeout:
            subprocess.run(["xdotool", "type", "--delay", "8",
                            f"echo ok > {root / 'newtab-probe'}"], check=False)
            key("Return")
            for _ in range(5):
                if (root / "newtab-probe").exists():
                    break
                time.sleep(0.1)
            if (root / "newtab-probe").exists():
                break
        if not (root / "newtab-probe").exists():
            raise AssertionError("View Crash Log did not open a responsive tab")

        # Erase All Data must request confirmation first; cancelling keeps data.
        open_menu()
        click_item(ERASE_ALL_DATA)
        time.sleep(0.3)
        if not crash_file.exists() or not session_file.exists():
            raise AssertionError("Erase All Data wiped files before confirmation")
        key("n")
        time.sleep(0.3)
        if not crash_file.exists() or not session_file.exists():
            raise AssertionError("cancelling Erase All Data still removed files")

        # Confirming with y removes crash logs and fixed session state.
        open_menu()
        click_item(ERASE_ALL_DATA)
        time.sleep(0.3)
        key("y")
        deadline = time.time() + 3.0
        while time.time() < deadline and (crash_file.exists() or session_file.exists()):
            time.sleep(0.1)
        if crash_file.exists():
            raise AssertionError("Erase All Data confirmation did not remove crash log")
        if session_file.exists():
            raise AssertionError("Erase All Data confirmation did not remove session")
    finally:
        process.terminate()
        try:
            process.wait(timeout=1.0)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=1.0)
print("real GUI unbound hamburger menu actions passed")
