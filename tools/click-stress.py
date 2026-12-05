#!/usr/bin/env python3
"""Clicks that get no answer: build/t-code on a display of its own, real mouse clicks over and over at the
moments users saw them ignored, each checked through the control socket. Two displays:
  X11      Xvfb, clicks through xdotool (XTEST)
  Wayland  GNOME's compositor, mutter, headless with a virtual monitor (--wayland); clicks and keys
           through mutter's RemoteDesktop D-Bus API, as remote desktop tools give them, which needs a
           PipeWire of its own (started too). The window is maximized with Super+Up.

A click into the editor moves its cursor to the line clicked; get-cursor tells whether it did, and how
long the answer took (one answered after 200 ms is listed as slow). A click that moved nothing within a
second is a miss: the script then notes whether keys still work (Down moves the cursor) and, on X11, how
many windows t-code shows (a dialog hidden behind the main window), the two questions to ask when it
happens on a desktop. Each menu round also checks the menu really opened (X11: one more window; Wayland:
Down moves the menu's selection, not the editor's cursor), so its clicks test something.

Scenarios, each repeated (counts below):
  start    t-code starts afresh with the project's tab restored, and the first clicks come at once
  switch   the project changes (the "project" socket command), and the first clicks come at once
  context  a right click opens the editor's menu, Escape closes it, then a click
  menubar  a click opens the File menu, Escape closes it, then a click
  files    a right click opens the Files panel's menu, Escape closes it, then a click
  away     the editor's menu is closed by a click elsewhere, then a click
A menu's closing is followed by 50 ms (CLOSED_S) before the click.

  tools/click-stress.py                    # all, with the default counts (a few minutes)
  tools/click-stress.py --scale 0.2        # a fifth of each count, quick
  tools/click-stress.py context away       # only these scenarios
  tools/click-stress.py --wayland          # on Wayland (mutter) instead of X11
Not part of make test: it is long and only reports. Everything runs in a temporary HOME and runtime dir
with its own display, D-Bus session (and PipeWire): the user's desktop, settings, session and log are
never touched.
"""
import argparse
import os
import shutil
import signal
import socket
import statistics
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
COUNTS = {"start": 40, "switch": 300, "context": 600, "menubar": 400, "files": 400, "away": 400}
ANSWER_S = 1.0  # a click whose cursor did not move by then is a miss
SLOW_S = 0.2    # an answer later than this is slow (counted and listed, not a miss)
# After a menu closes, the next click waits this long: on Wayland a click within ~30 ms of closing goes to
# the closing popup (its grab is not undone yet), far faster than a person clicks.
CLOSED_S = 0.05
SESSION_CONF = """<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig><type>session</type><listen>unix:tmpdir=/tmp</listen><auth>EXTERNAL</auth>
<policy context="default"><allow send_destination="*" eavesdrop="true"/><allow eavesdrop="true"/>
<allow own="*"/></policy></busconfig>
"""


def xdo(*args):
    return subprocess.run(["xdotool", *map(str, args)], capture_output=True, text=True).stdout.strip()


class X11:
    """Xvfb and xdotool; coordinates are in the t-code window, which is moved to 0,0 and sized 1400x900."""

    tools = ("Xvfb", "xdotool")

    def __init__(self, env, work):
        display = 100 + os.getpid() % 100
        self.server = subprocess.Popen(["Xvfb", f":{display}", "-screen", "0", "1600x1000x24", "-nolisten", "tcp"],
                                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        env.pop("WAYLAND_DISPLAY", None)
        env.update(DISPLAY=f":{display}", GDK_BACKEND="x11")
        os.environ["DISPLAY"] = env["DISPLAY"]
        self.window = None
        time.sleep(1)

    def wrapper(self, work):  # t-code gets a D-Bus session of its own
        return ["dbus-run-session", "--config-file=" + os.path.join(work, "session.conf"), "--"]

    def place(self, t):
        until = time.monotonic() + 20
        self.window = None
        while time.monotonic() < until and not self.window:
            ids = xdo("search", "--onlyvisible", "--pid", t.pid).split()
            self.window = ids[-1] if ids else None
            time.sleep(0.02)
        if not self.window:
            raise RuntimeError("t-code showed no window")
        xdo("windowsize", self.window, 1400, 900, "windowmove", self.window, 0, 0)

    def click(self, x, y, button=1):
        xdo("mousemove", "--window", self.window, x, y, "click", button)

    def key(self, name):
        xdo("key", "--clearmodifiers", name)

    def windows(self, t):
        return len(xdo("search", "--onlyvisible", "--pid", t.pid).split())

    def close(self):
        self.server.terminate()


KEYSYMS = {"Escape": 0xFF1B, "Up": 0xFF52, "Down": 0xFF54, "Home": 0xFF50, "End": 0xFF57,
           "ctrl": 0xFFE3, "super": 0xFFEB}
BUTTONS = {1: 0x110, 3: 0x111}  # BTN_LEFT, BTN_RIGHT


class Wayland:
    """mutter --headless with a 1400x900 virtual monitor; t-code's window maximized fills it, so window and
    monitor coordinates are the same. Input goes through org.gnome.Mutter.RemoteDesktop."""

    tools = ("mutter", "pipewire", "dbus-daemon")

    def __init__(self, env, work):
        from gi.repository import Gio, GLib
        self.GLib = GLib
        self.bus_daemon = subprocess.Popen(["dbus-daemon", "--config-file=" + os.path.join(work, "session.conf"),
                                            "--nofork", "--print-address=1"], stdout=subprocess.PIPE, env=env, text=True)
        address = self.bus_daemon.stdout.readline().strip()
        env.pop("DISPLAY", None)
        env.update(DBUS_SESSION_BUS_ADDRESS=address, WAYLAND_DISPLAY="t-code-stress", GDK_BACKEND="wayland")
        log = open(os.path.join(work, "compositor.log"), "w")
        self.children = [subprocess.Popen(["pipewire"], env=env, stdout=log, stderr=log)]
        time.sleep(0.5)
        self.children.append(subprocess.Popen(
            ["mutter", "--headless", "--virtual-monitor", "1400x900", "--wayland", "--no-x11",
             "--wayland-display", env["WAYLAND_DISPLAY"]], env=env, stdout=log, stderr=log))
        flags = Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION
        self.bus = Gio.DBusConnection.new_for_address_sync(address, flags, None, None)
        until = time.monotonic() + 15
        while True:
            try:
                rd = self.call("org.gnome.Mutter.RemoteDesktop", "/org/gnome/Mutter/RemoteDesktop",
                               "org.gnome.Mutter.RemoteDesktop", "CreateSession")[0]
                break
            except GLib.Error:
                if time.monotonic() > until:
                    raise RuntimeError("mutter did not start (see compositor.log)")
                time.sleep(0.2)
        self.session = rd
        sid = self.call("org.gnome.Mutter.RemoteDesktop", rd, "org.freedesktop.DBus.Properties", "Get",
                        ("org.gnome.Mutter.RemoteDesktop.Session", "SessionId"), "(ss)")[0]
        cast = self.call("org.gnome.Mutter.ScreenCast", "/org/gnome/Mutter/ScreenCast", "org.gnome.Mutter.ScreenCast",
                         "CreateSession", ({"remote-desktop-session-id": GLib.Variant("s", sid)},), "(a{sv})")[0]
        self.stream = self.call("org.gnome.Mutter.ScreenCast", cast, "org.gnome.Mutter.ScreenCast.Session",
                                "RecordMonitor", ("Meta-0", {}), "(sa{sv})")[0]
        self.rd("Start")

    def call(self, name, path, iface, method, args=None, sig=None):
        params = self.GLib.Variant(sig, args) if sig else None
        return self.bus.call_sync(name, path, iface, method, params, None, 0, 5000, None).unpack()

    def rd(self, method, args=None, sig=None):
        return self.call("org.gnome.Mutter.RemoteDesktop", self.session, "org.gnome.Mutter.RemoteDesktop.Session",
                         method, args, sig)

    def wrapper(self, work):  # t-code is a client of the compositor's session bus
        return []

    def place(self, t):
        until = time.monotonic() + 20
        while time.monotonic() < until and t.send("get-project") is None:
            time.sleep(0.02)
        time.sleep(0.3)
        self.key("super+Up")
        time.sleep(0.5)

    def click(self, x, y, button=1):
        self.rd("NotifyPointerMotionAbsolute", (self.stream, float(x), float(y)), "(sdd)")
        self.rd("NotifyPointerButton", (BUTTONS[button], True), "(ib)")
        self.rd("NotifyPointerButton", (BUTTONS[button], False), "(ib)")

    def key(self, name):
        syms = [KEYSYMS[k] for k in name.split("+")]
        for sym in syms:
            self.rd("NotifyKeyboardKeysym", (sym, True), "(ub)")
        for sym in reversed(syms):
            self.rd("NotifyKeyboardKeysym", (sym, False), "(ub)")

    def windows(self, t):
        return None  # a Wayland client's windows are not visible from outside

    def close(self):
        for child in reversed(self.children):
            child.terminate()
            try:
                child.wait(5)
            except subprocess.TimeoutExpired:
                child.kill()
        self.bus_daemon.terminate()


class TCode:
    """One t-code process on the shared display, with its socket."""

    def __init__(self, env, work, project, display):
        self.env, self.work = env, work
        self.proc = subprocess.Popen(
            [*display.wrapper(work), os.path.join(ROOT, "build", "t-code"), project],
            cwd=project, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
        self.pid = self.find_pid()
        self.sock = os.path.join(env["XDG_RUNTIME_DIR"], f"t-code-{self.pid}.sock")
        display.place(self)

    def find_pid(self):
        until = time.monotonic() + 20
        mine = "XDG_RUNTIME_DIR=" + self.env["XDG_RUNTIME_DIR"]
        while time.monotonic() < until:
            out = subprocess.run(["pgrep", "-x", "t-code", "-U", str(os.getuid())], capture_output=True,
                                 text=True).stdout.split()
            for pid in out:
                try:
                    with open(f"/proc/{pid}/environ", "rb") as f:
                        if mine.encode() in f.read().split(b"\0"):
                            return int(pid)
                except OSError:
                    pass
            time.sleep(0.02)
        raise RuntimeError("t-code did not start")

    def send(self, request, timeout=0.5):
        try:
            s = socket.socket(socket.AF_UNIX)
            s.settimeout(timeout)
            s.connect(self.sock)
            s.sendall(request.encode() + b"\0")
            out = b""
            while not out.endswith(b"\n") and not out.endswith(b"\0"):
                chunk = s.recv(65536)
                if not chunk:
                    break
                out += chunk
            s.close()
            return out.decode(errors="replace").strip("\n\0")
        except OSError:
            return None

    def line(self):
        answer = self.send("get-cursor")
        try:
            return int(answer.split()[0])
        except (AttributeError, ValueError, IndexError):
            return None

    def quit(self):
        try:
            os.kill(self.pid, signal.SIGTERM)
        except OSError:
            pass
        try:
            self.proc.wait(10)
        except subprocess.TimeoutExpired:
            os.killpg(self.proc.pid, signal.SIGKILL)
            self.proc.wait()


class Stress:
    def __init__(self, scale, display_class):
        self.scale = scale
        self.work = tempfile.mkdtemp(prefix="t-code-clicks-")
        home = os.path.join(self.work, "home")
        self.env = dict(os.environ)
        self.env.pop("DBUS_SESSION_BUS_ADDRESS", None)
        self.env.update(HOME=home, XDG_CONFIG_HOME=home + "/.config", XDG_STATE_HOME=home + "/.local/state",
                        XDG_CACHE_HOME=home + "/.cache", XDG_DATA_HOME=home + "/.local/share",
                        XDG_RUNTIME_DIR=tempfile.mkdtemp(prefix="tcc."),
                        GDK_DEBUG="no-portals", GTK_USE_PORTAL="0", GTK_A11Y="none")
        os.chmod(self.env["XDG_RUNTIME_DIR"], 0o700)
        os.makedirs(self.env["XDG_CONFIG_HOME"] + "/t-code")
        with open(self.env["XDG_CONFIG_HOME"] + "/t-code/session.ini", "w") as f:
            f.write("[settings]\ncheck-updates=false\nreopen-last-project=false\nautosave=false\n")
        with open(os.path.join(self.work, "session.conf"), "w") as f:
            f.write(SESSION_CONF)
        self.projects = []
        for name in ("one", "two"):
            path = os.path.join(self.work, name)
            os.makedirs(path)
            with open(os.path.join(path, "main.c"), "w") as f:
                # short enough to fit the window: no scrolling, so a place is always the same line
                f.write("".join(f"int line_{i} = {i}; /* {name} */\n" for i in range(1, 26)))
            for i in range(30):
                with open(os.path.join(path, f"file_{i:02d}.c"), "w") as f:
                    f.write(f"int f{i};\n")
            self.projects.append(path)
        self.display = display_class(self.env, self.work)
        self.t = None
        self.results = {}  # scenario -> [latencies (s) of answered clicks], misses
        self.misses = []
        self.opened = {}  # popup scenarios: how many times the menu was seen open
        self.slow = []  # (seconds, scenario, when) of answers later than SLOW_S
        self.first_click = []  # start: seconds from the tab restored to the first click answered (None: never)

    # The editor and its two click targets ------------------------------------------------------

    def open_main(self, project):
        self.t.send(f"open {project}/main.c")
        until = time.monotonic() + 10
        while time.monotonic() < until and self.t.send("get-file") != f"{project}/main.c":
            time.sleep(0.02)

    def calibrate(self):
        """Two places in the editor whose clicks put the cursor on two different lines: a place counts once
        a click there moved the cursor (the first ones may come before the editor takes clicks)."""
        self.targets = []
        for y in (300, 480):
            line = None
            for _ in range(50):
                before = self.t.line()
                self.display.click(700, y)
                until = time.monotonic() + 0.5
                while time.monotonic() < until and self.t.line() == before:
                    time.sleep(0.01)
                line = self.t.line()
                if line and line != before:
                    break
                self.display.key("ctrl+Home" if before != 1 else "ctrl+End")  # move it elsewhere
                time.sleep(0.1)
            if not line or (self.targets and line == self.targets[0][1]):
                raise RuntimeError("clicks into the editor move no cursor")
            self.targets.append((y, line))
        self.next = 0

    def click_editor(self, scenario):
        """Clicks the target the cursor is not on; records how long the cursor took to move there."""
        y, want = self.targets[self.next]
        self.next ^= 1
        self.display.click(700, y)
        start = time.monotonic()  # xdotool has sent the click by now
        while time.monotonic() - start < ANSWER_S:
            if self.t.line() == want:
                took = time.monotonic() - start
                self.results.setdefault(scenario, [[], 0])[0].append(took)
                if took > SLOW_S:
                    self.slow.append((took, scenario, round(start - self.started, 1)))
                return True
            time.sleep(0.005)
        self.miss(scenario, want)
        return False

    def miss(self, scenario, want):
        r = self.results.setdefault(scenario, [[], 0])
        r[1] += 1
        windows = self.display.windows(self.t)
        before = self.t.line()
        self.display.key("Up" if before and before > 1 else "Down")
        time.sleep(0.3)
        after = self.t.line()
        keys = before is not None and after is not None and after != before
        self.misses.append(dict(scenario=scenario, want=want, line=before, keys_work=keys, windows=windows,
                                at=round(time.monotonic() - self.started, 1)))
        print(f"  miss in {scenario}: cursor on {before}, wanted {want}; keys "
              f"{'work' if keys else 'dead'}" + (f"; {windows} visible windows" if windows else ""), flush=True)
        self.display.key("Escape")
        time.sleep(0.2)

    # Scenarios -----------------------------------------------------------------------------------

    def count(self, name):
        return max(1, int(COUNTS[name] * self.scale))

    def run_start(self):
        for i in range(self.count("start")):
            if self.t:
                self.t.quit()
            self.t = TCode(self.env, self.work, self.projects[0], self.display)
            until = time.monotonic() + 10  # the restored tab, then clicks at once
            while (i and time.monotonic() < until and
                   self.t.send("get-file") != f"{self.projects[0]}/main.c"):
                time.sleep(0.01)
            if not hasattr(self, "targets"):  # the first start: the tab the next ones get back
                self.open_main(self.projects[0])
                time.sleep(0.5)
                self.calibrate()
                continue
            # how long after its tab is back until a click moves the cursor (clicking every 50 ms)
            restored, before = time.monotonic(), self.t.line()
            answered = None
            while time.monotonic() - restored < 10 and answered is None:
                self.display.click(700, self.targets[0][0])
                time.sleep(0.05)
                if self.t.line() == self.targets[0][1] != before:
                    answered = time.monotonic() - restored
            self.first_click.append(answered)
            self.next = 1
            for _ in range(3):
                self.click_editor("start")

    def ensure(self):
        if not self.t:
            self.t = TCode(self.env, self.work, self.projects[0], self.display)
            self.open_main(self.projects[0])
            time.sleep(0.5)
            self.calibrate()

    def run_switch(self):
        self.ensure()
        for i in range(self.count("switch")):
            project = self.projects[(i + 1) % 2]
            self.t.send(f"project {project}")
            until = time.monotonic() + 10
            while time.monotonic() < until and self.t.send("get-file") != f"{project}/main.c":
                time.sleep(0.01)
            if self.t.send("get-file") != f"{project}/main.c":
                self.open_main(project)
            for _ in range(2):
                self.click_editor("switch")

    def popup_then_click(self, scenario, open_popup, close_by_click=False):
        self.ensure()
        base = self.display.windows(self.t)
        for _ in range(self.count(scenario)):
            open_popup()
            if base is not None:  # X11: the menu is one more window
                until = time.monotonic() + 0.5
                while time.monotonic() < until and self.display.windows(self.t) <= base:
                    time.sleep(0.005)
                opened = self.display.windows(self.t) > base
            else:  # Wayland: with the menu open, Down moves its selection and leaves the editor's cursor
                time.sleep(0.15)
                before = self.t.line()
                self.display.key("Down")
                time.sleep(0.1)
                opened = before is not None and self.t.line() == before
                if not opened:
                    self.display.key("Up")
            if opened:
                self.opened[scenario] = self.opened.get(scenario, 0) + 1
            if close_by_click:  # a click elsewhere closes it (GTK takes that click)
                self.display.click(1100, 860)
            else:
                self.display.key("Escape")
            time.sleep(CLOSED_S)
            self.click_editor(scenario)

    def run_context(self):
        self.popup_then_click("context", lambda: self.display.click(700, 400, 3))

    def run_away(self):
        self.popup_then_click("away", lambda: self.display.click(700, 400, 3), True)

    def run_menubar(self):
        self.popup_then_click("menubar", lambda: self.display.click(70, 18))

    def run_files(self):
        self.popup_then_click("files", lambda: self.display.click(120, 160, 3))

    # Report ----------------------------------------------------------------------------------------

    def report(self):
        print("\nscenario   clicks  missed    slow  answer p50 / p95 / max (ms)")
        total = missed = 0
        for name in COUNTS:
            if name not in self.results:
                continue
            times, misses = self.results[name]
            total += len(times) + misses
            missed += misses
            if times:
                times.sort()
                p95 = times[min(len(times) - 1, int(len(times) * 0.95))]
                spread = f"{statistics.median(times) * 1000:.0f} / {p95 * 1000:.0f} / {times[-1] * 1000:.0f}"
            else:
                spread = "-"
            slow = sum(1 for s in self.slow if s[1] == name)
            print(f"{name:9}  {len(times) + misses:6}  {misses:6}  {slow:6}  {spread}")
        print(f"all        {total:6}  {missed:6}  {len(self.slow):6}")
        for name, times in self.opened.items():
            print(f"{name}: the menu was seen open {times} of {self.count(name)} times")
        for name in ("context", "menubar", "files", "away"):
            if name in self.results and name not in self.opened:
                print(f"{name}: the menu was never seen open: its clicks test nothing")
        if self.first_click:
            known = sorted(t for t in self.first_click if t is not None)
            print(f"start: first click answered after its tab came back: "
                  + (f"median {statistics.median(known) * 1000:.0f} ms, max {known[-1] * 1000:.0f} ms" if known else "-")
                  + f"; never within 10 s: {self.first_click.count(None)} of {len(self.first_click)}")
        for took, name, when in sorted(self.slow, reverse=True)[:10]:
            print(f"  slow: {took * 1000:.0f} ms in {name}, {when} s after the start")
        return missed

    def close(self):
        if self.t:
            self.t.quit()
        self.display.close()
        shutil.rmtree(self.work, ignore_errors=True)
        shutil.rmtree(self.env["XDG_RUNTIME_DIR"], ignore_errors=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("scenarios", nargs="*", choices=[*COUNTS, []], help="the scenarios to run (default: all)")
    parser.add_argument("--scale", type=float, default=1.0, help="multiplies every scenario's count")
    parser.add_argument("--wayland", action="store_true", help="on mutter (Wayland) instead of Xvfb (X11)")
    args = parser.parse_args()
    display = Wayland if args.wayland else X11
    for tool in (*display.tools, "dbus-run-session", "pgrep"):
        if not shutil.which(tool):
            sys.exit(f"{tool} is not installed")
    if not os.access(os.path.join(ROOT, "build", "t-code"), os.X_OK):
        subprocess.run(["make", "-C", ROOT], check=True, stdout=subprocess.DEVNULL)
    stress = Stress(args.scale, display)
    stress.started = time.monotonic()
    try:
        for name in args.scenarios or COUNTS:
            print(f"{name}: {stress.count(name)} rounds", flush=True)
            getattr(stress, "run_" + name)()
        missed = stress.report()
    finally:
        stress.close()
    sys.exit(1 if missed else 0)


if __name__ == "__main__":
    main()
