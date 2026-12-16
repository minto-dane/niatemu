"""Private X server isolation for GUI tests.

Every xdotool-driven GUI test historically shared one X display, so windows
from concurrent or previous tests overlapped the click coordinates and stole
focus — the source of the flaky GUI suite. This helper gives each test its own
Xvfb instance (plus openbox when available, since reliable focus activation
needs a WM) and tears it down afterwards. XTEST modifiers are explicitly
released at startup: an interrupted xdotool key sequence leaves modifiers
logically pressed in the server, and phantom ctrl+shift input then fires into
every subsequently focused window.
"""
import os
import subprocess
import time


def _display_free(number):
    return not os.path.exists(f"/tmp/.X{number}-lock")


def start_private_xserver(width=1280, height=800):
    """Start a private Xvfb (+openbox if present) on a free display number.

    Returns (display, xvfb_proc, wm_proc_or_none). Caller must invoke
    stop_private_xserver with the returned tuple."""
    for attempt in range(40, 99):
        if _display_free(attempt):
            number = attempt
            break
    else:
        raise RuntimeError("no free X display number")
    display = f":{number}"
    xvfb = subprocess.Popen(
        ["Xvfb", display, "-screen", "0", f"{width}x{height}x24"],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    deadline = time.time() + 5.0
    while time.time() < deadline:
        if os.path.exists(f"/tmp/.X{number}-lock"):
            break
        if xvfb.poll() is not None:
            raise RuntimeError("Xvfb failed to start")
        time.sleep(0.05)
    env = dict(os.environ)
    env["DISPLAY"] = display
    # a test-private Xvfb must not be bypassed by SDL autodetecting the host
    # Wayland session (libwayland defaults to wayland-0 even when
    # WAYLAND_DISPLAY is unset). without this, a failed/racing Xvfb start
    # makes the app open windows on the user's real desktop instead of the
    # private display.
    env.pop("WAYLAND_DISPLAY", None)
    env.pop("WAYLAND_SOCKET", None)
    env["SDL_VIDEODRIVER"] = "x11"
    os.environ.pop("WAYLAND_DISPLAY", None)
    os.environ.pop("WAYLAND_SOCKET", None)
    os.environ["SDL_VIDEODRIVER"] = "x11"
    # real desktop sessions always have a dbus session bus; without one,
    # libdbus autolaunch races when two terminals start at the same time —
    # the loser of the autolaunch race kills its redundant dbus-daemon and
    # eats a multi-second retry sleep inside the platform libraries, which
    # made concurrently started windows map seconds late. provide the bus
    # a real session would have instead of testing an environment no user
    # ever runs.
    bus_pid = None
    if subprocess.run(["sh", "-c", "command -v dbus-daemon"],
                      stdout=subprocess.DEVNULL, check=False).returncode == 0:
        probe = subprocess.run(
            ["dbus-daemon", "--session", "--print-address", "--fork", "--print-pid"],
            stdout=subprocess.PIPE, text=True, env=env, check=False)
        parts = probe.stdout.split()
        if probe.returncode == 0 and len(parts) >= 2:
            os.environ["DBUS_SESSION_BUS_ADDRESS"] = parts[0]
            env["DBUS_SESSION_BUS_ADDRESS"] = parts[0]
            bus_pid = int(parts[1])
    wm = None
    openbox = subprocess.run(["sh", "-c", "command -v openbox"],
                             stdout=subprocess.DEVNULL, check=False).returncode == 0
    if openbox:
        rc_xml = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                              "openbox-rc.xml")
        wm = subprocess.Popen(["openbox", "--config-file", rc_xml], env=env,
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        # the WM must be managing before any client maps, or focus/raise
        # behavior is undefined and clicks land nowhere; a window that maps
        # pre-WM never gets proper activation. there is no reliable ready
        # signal, so give it real time.
        time.sleep(1.2)
    # release any modifiers that a previous interrupted XTEST sequence may
    # have left pressed in this fresh server (insurance: cheap and idempotent)
    time.sleep(0.2)
    for key in ("ctrl", "shift", "alt", "super"):
        subprocess.run(["xdotool", "keyup", key], env=env,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
    return display, xvfb, wm, bus_pid


def stop_private_xserver(display, xvfb, wm, bus_pid=None):
    if bus_pid is not None:
        subprocess.run(["kill", str(bus_pid)], check=False,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for proc in (wm, xvfb):
        if proc is not None and proc.poll() is None:
            proc.terminate()
    deadline = time.time() + 3.0
    for proc in (wm, xvfb):
        if proc is None:
            continue
        while time.time() < deadline:
            if proc.poll() is not None:
                break
            time.sleep(0.05)
        if proc.poll() is None:
            proc.kill()


class private_display:
    """Context manager: with private_display() as display: ..."""

    def __init__(self):
        self.display = None
        self.xvfb = None
        self.wm = None
        self.bus_pid = None

    def __enter__(self):
        self.display, self.xvfb, self.wm, self.bus_pid = start_private_xserver()
        os.environ["DISPLAY"] = self.display
        return self.display

    def __exit__(self, exc_type, exc, tb):
        stop_private_xserver(self.display, self.xvfb, self.wm, self.bus_pid)
        return False
