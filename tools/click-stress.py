#!/usr/bin/env python3
"""Clicks that get no answer: build/t-code on its own Xvfb, real mouse clicks (xdotool, XTEST) over and
over at the moments users saw them ignored, each checked through the control socket.

A click into the editor moves its cursor to the line clicked; get-cursor tells whether it did, and how
long the answer took (one answered after 200 ms is listed as slow). A click that moved nothing within a
second is a miss: the script then notes whether keys still work
(Down moves the cursor) and how many windows t-code shows (a dialog hidden behind the main window),
the two questions to ask when it happens on a desktop.

Scenarios, each repeated (counts below):
  start    t-code starts afresh with the project's tab restored, and the first clicks come at once
  switch   the project changes (the "project" socket command), and the first clicks come at once
  context  a right click opens the editor's menu, Escape closes it, then a click
  menubar  a click opens the File menu, Escape closes it, then a click
  files    a right click opens the Files panel's menu, Escape closes it, then a click
  away     the editor's menu is closed by a click elsewhere, then a click

  tools/click-stress.py                    # all, with the default counts (a few minutes)
  tools/click-stress.py --scale 0.2        # a fifth of each count, quick
  tools/click-stress.py context away       # only these scenarios
Not part of make test: it is long and only reports. Everything runs in a temporary HOME on its own
X server (no Wayland): the user's desktop, settings, session and log are never touched.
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
SESSION_CONF = """<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig><type>session</type><listen>unix:tmpdir=/tmp</listen><auth>EXTERNAL</auth>
<policy context="default"><allow send_destination="*" eavesdrop="true"/><allow eavesdrop="true"/>
<allow own="*"/></policy></busconfig>
"""


def xdo(*args):
    return subprocess.run(["xdotool", *map(str, args)], capture_output=True, text=True).stdout.strip()


class TCode:
    """One t-code process on the shared X server, with its socket and window."""

    def __init__(self, env, work, project):
        self.env, self.work = env, work
        self.proc = subprocess.Popen(
            ["dbus-run-session", "--config-file=" + os.path.join(work, "session.conf"), "--",
             os.path.join(ROOT, "build", "t-code"), project],
            cwd=project, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
        self.pid = self.find_pid()
        self.sock = os.path.join(env["XDG_RUNTIME_DIR"], f"t-code-{self.pid}.sock")
        self.window = None
        until = time.monotonic() + 20
        while time.monotonic() < until and not self.window:
            ids = xdo("search", "--onlyvisible", "--pid", self.pid).split()
            self.window = ids[-1] if ids else None
            time.sleep(0.02)
        if not self.window:
            raise RuntimeError("t-code showed no window")
        self.mapped_at = time.monotonic()
        xdo("windowsize", self.window, 1400, 900, "windowmove", self.window, 0, 0)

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

    def windows(self):
        return len(xdo("search", "--onlyvisible", "--pid", self.pid).split())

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
    def __init__(self, scale):
        self.scale = scale
        self.work = tempfile.mkdtemp(prefix="t-code-clicks-")
        home = os.path.join(self.work, "home")
        self.env = dict(os.environ)
        self.env.pop("WAYLAND_DISPLAY", None)
        self.env.update(HOME=home, XDG_CONFIG_HOME=home + "/.config", XDG_STATE_HOME=home + "/.local/state",
                        XDG_CACHE_HOME=home + "/.cache", XDG_DATA_HOME=home + "/.local/share",
                        XDG_RUNTIME_DIR=tempfile.mkdtemp(prefix="tcc."), GDK_BACKEND="x11",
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
        display = 100 + os.getpid() % 100
        self.xvfb = subprocess.Popen(["Xvfb", f":{display}", "-screen", "0", "1600x1000x24", "-nolisten", "tcp"],
                                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.env["DISPLAY"] = os.environ["DISPLAY"] = f":{display}"
        time.sleep(1)
        self.t = None
        self.results = {}  # scenario -> [latencies (s) of answered clicks], misses
        self.misses = []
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
                xdo("mousemove", "--window", self.t.window, 700, y, "click", 1)
                until = time.monotonic() + 0.5
                while time.monotonic() < until and self.t.line() == before:
                    time.sleep(0.01)
                line = self.t.line()
                if line and line != before:
                    break
                xdo("key", "--clearmodifiers", "ctrl+Home" if before != 1 else "ctrl+End")  # move it elsewhere
                time.sleep(0.1)
            if not line or (self.targets and line == self.targets[0][1]):
                raise RuntimeError("clicks into the editor move no cursor")
            self.targets.append((y, line))
        self.next = 0

    def click_editor(self, scenario):
        """Clicks the target the cursor is not on; records how long the cursor took to move there."""
        y, want = self.targets[self.next]
        self.next ^= 1
        xdo("mousemove", "--window", self.t.window, 700, y, "click", 1)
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
        windows = self.t.windows()
        before = self.t.line()
        xdo("key", "--clearmodifiers", "Up" if before and before > 1 else "Down")
        time.sleep(0.3)
        after = self.t.line()
        keys = before is not None and after is not None and after != before
        self.misses.append(dict(scenario=scenario, want=want, line=before, keys_work=keys, windows=windows,
                                at=round(time.monotonic() - self.started, 1)))
        print(f"  miss in {scenario}: cursor on {before}, wanted {want}; keys "
              f"{'work' if keys else 'dead'}; {windows} visible windows", flush=True)
        xdo("key", "Escape")
        time.sleep(0.2)

    # Scenarios -----------------------------------------------------------------------------------

    def count(self, name):
        return max(1, int(COUNTS[name] * self.scale))

    def run_start(self):
        for i in range(self.count("start")):
            if self.t:
                self.t.quit()
            self.t = TCode(self.env, self.work, self.projects[0])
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
                xdo("mousemove", "--window", self.t.window, 700, self.targets[0][0], "click", 1)
                time.sleep(0.05)
                if self.t.line() == self.targets[0][1] != before:
                    answered = time.monotonic() - restored
            self.first_click.append(answered)
            self.next = 1
            for _ in range(3):
                self.click_editor("start")

    def ensure(self):
        if not self.t:
            self.t = TCode(self.env, self.work, self.projects[0])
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
        base = self.t.windows()
        for _ in range(self.count(scenario)):
            open_popup()
            until = time.monotonic() + 0.5
            while time.monotonic() < until and self.t.windows() <= base:
                time.sleep(0.005)
            if close_by_click:  # a click elsewhere closes it (GTK takes that click)
                xdo("mousemove", "--window", self.t.window, 1100, 860, "click", 1)
            else:
                xdo("key", "Escape")
            self.click_editor(scenario)

    def run_context(self):
        self.popup_then_click("context", lambda: xdo("mousemove", "--window", self.t.window, 700, 400, "click", 3))

    def run_away(self):
        self.popup_then_click("away", lambda: xdo("mousemove", "--window", self.t.window, 700, 400, "click", 3), True)

    def run_menubar(self):
        self.popup_then_click("menubar", lambda: xdo("mousemove", "--window", self.t.window, 70, 18, "click", 1))

    def run_files(self):
        self.popup_then_click("files", lambda: xdo("mousemove", "--window", self.t.window, 120, 160, "click", 3))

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
        self.xvfb.terminate()
        shutil.rmtree(self.work, ignore_errors=True)
        shutil.rmtree(self.env["XDG_RUNTIME_DIR"], ignore_errors=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("scenarios", nargs="*", choices=[*COUNTS, []], help="the scenarios to run (default: all)")
    parser.add_argument("--scale", type=float, default=1.0, help="multiplies every scenario's count")
    args = parser.parse_args()
    for tool in ("Xvfb", "xdotool", "dbus-run-session", "pgrep"):
        if not shutil.which(tool):
            sys.exit(f"{tool} is not installed")
    if not os.access(os.path.join(ROOT, "build", "t-code"), os.X_OK):
        subprocess.run(["make", "-C", ROOT], check=True, stdout=subprocess.DEVNULL)
    stress = Stress(args.scale)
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
