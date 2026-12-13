import os, subprocess, sys, tempfile, time
os.environ["XDG_CONFIG_HOME"] = tempfile.mkdtemp(prefix="niatemu-ro-")
os.environ["XDG_STATE_HOME"] = tempfile.mkdtemp(prefix="niatemu-ro-state-")
sys.path.insert(0, '/home/ubuntu/repos/aegis-term/tests')
from gui_xserver import start_private_xserver, stop_private_xserver
display, xvfb, wm, bus_pid = start_private_xserver()
os.environ["DISPLAY"] = display
import atexit
atexit.register(stop_private_xserver, display, xvfb, wm, bus_pid)

from pathlib import Path
proc = subprocess.Popen([str(Path(sys.argv[1]).resolve()), '/bin/sh'],
                        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
time.sleep(2.0)
def xd(*args):
    return subprocess.run(['xdotool'] + [str(a) for a in args], capture_output=True, text=True).stdout.strip()
win = None
deadline = time.time() + 8
while time.time() < deadline and not win:
    for c in xd('search', '--class', 'niatemu').split():
        owner = subprocess.run(['xprop', '-id', c, '_NET_WM_PID'], capture_output=True, text=True).stdout
        if str(proc.pid) in owner: win = c; break
    time.sleep(0.1)
assert win
subprocess.run(['wmctrl', '-i', '-a', hex(int(win))], capture_output=True)
time.sleep(0.8)
def key(chord): subprocess.run(['xdotool', 'key', '--window', win, chord], check=True)
def typecmd(cmd):
    subprocess.run(['xdotool', 'type', '--window', win, '--delay', '12', cmd], check=True)
    key('Return')
def title():
    return subprocess.check_output(['xdotool', 'getwindowname', win], text=True).strip()

typecmd("printf '\\033]0;keep-tab\\007'"); time.sleep(0.6)
key('ctrl+shift+t'); time.sleep(0.7)
typecmd("printf '\\033]0;victim-tab\\007'"); time.sleep(0.8)
typecmd('echo VICTIM-MARKER-12345')
time.sleep(0.6)
print('active:', title(), flush=True)
key('ctrl+shift+w')
time.sleep(1.0)
print('after close:', title(), flush=True)
assert title() == 'keep-tab'
# reopen with ctrl+shift+l
key('ctrl+shift+l')
time.sleep(1.5)
t = title()
print('after reopen:', t, flush=True)
assert t == 'victim-tab', f'expected victim-tab, got {t!r}'
subprocess.run(['import', '-window', 'root', '-display', display, '/tmp/ro_final.png'], check=False)
print('real GUI tab reopen passed', flush=True)
