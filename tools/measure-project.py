#!/usr/bin/env python3
"""What t-code costs on another project: build/t-code on its own Xvfb (a temporary HOME, no Wayland)
opens a project, shows files of it one by one over the control socket like tools/measure.sh does for
the C reference (GTK draws with cairo, as on Broadway there: GL on Xvfb would add Mesa's llvmpipe), waits for the servers to settle, then prints tools/proc-report.sh for it (PSS by
program). Repeated, as servers vary between runs.

  tools/measure-project.py <project> <glob>...      e.g. ~/src/app '**/*.py'
  tools/measure-project.py -n 3 -f 25 -w 60 <project> '*.py' 'src/*.c'
    -n runs (default 3), -f files at most (default 25, taken in sorted order from the globs in turn),
    -w seconds after the last file before measuring (default 45)
    --in-order: all files of the first glob, then the second, ... (the last glob's files are shown last)
    -s KEY=VALUE: a setting for the run (repeatable), e.g. -s server-hidden-seconds=-1
  The environment passes through to t-code and its servers (e.g. GOGC=50 for gopls). After the report, the
  CPU seconds each program used since it started.
"""
import argparse
import glob
import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SESSION_CONF = """<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig><type>session</type><listen>unix:tmpdir=/tmp</listen><auth>EXTERNAL</auth>
<policy context="default"><allow send_destination="*" eavesdrop="true"/><allow eavesdrop="true"/>
<allow own="*"/></policy></busconfig>
"""


def files_of(project, patterns, most, in_order=False):
    """Files from the globs in turn (each sorted), round robin, so a mixed project gets each kind; in_order:
    each glob's files (at most an equal share) after the previous glob's."""
    lists = [sorted(p for p in glob.glob(os.path.join(project, pattern), recursive=True) if os.path.isfile(p))
             for pattern in patterns]
    if in_order:
        share = most // len(lists)
        return [f for i, each in enumerate(lists) for f in each[:share + (most % len(lists) if i == len(lists) - 1 else 0)]]
    chosen = []
    while len(chosen) < most and any(lists):
        for each in lists:
            if each and len(chosen) < most:
                chosen.append(each.pop(0))
    return chosen


def send(sock, request):
    s = socket.socket(socket.AF_UNIX)
    s.settimeout(2)
    s.connect(sock)
    s.sendall(request.encode() + b"\0")
    s.close()


def cpu_by_program(root):
    """CPU seconds each program under root (root included) has used since it started, children it waited for
    included: name -> seconds."""
    parents, stats = {}, {}
    for entry in os.listdir("/proc"):
        if not entry.isdigit():
            continue
        try:
            with open(f"/proc/{entry}/stat") as f:
                stat = f.read()
        except OSError:
            continue
        name = stat[stat.index("(") + 1:stat.rindex(")")]
        fields = stat[stat.rindex(")") + 2:].split()
        parents[int(entry)] = int(fields[1])
        stats[int(entry)] = (name, sum(int(v) for v in fields[11:15]))
    totals = {}
    for p, (name, ticks) in stats.items():
        q = p
        while q > 1 and q != root:
            q = parents.get(q, 0)
        if q == root:
            totals[name] = totals.get(name, 0) + ticks / os.sysconf("SC_CLK_TCK")
    return totals


def run_once(project, files, wait, settings):
    work = tempfile.mkdtemp(prefix="t-code-measure-")
    home = os.path.join(work, "home")
    env = dict(os.environ)
    env.pop("WAYLAND_DISPLAY", None)
    env.update(HOME=home, XDG_CONFIG_HOME=home + "/.config", XDG_STATE_HOME=home + "/.local/state",
               XDG_CACHE_HOME=home + "/.cache", XDG_DATA_HOME=home + "/.local/share",
               XDG_RUNTIME_DIR=tempfile.mkdtemp(prefix="tcm."), GDK_BACKEND="x11", GDK_DEBUG="no-portals",
               GTK_USE_PORTAL="0", GTK_A11Y="none", GSK_RENDERER="cairo")
    os.chmod(env["XDG_RUNTIME_DIR"], 0o700)
    os.makedirs(env["XDG_CONFIG_HOME"] + "/t-code")
    with open(env["XDG_CONFIG_HOME"] + "/t-code/session.ini", "w") as f:
        f.write("[settings]\ncheck-updates=false\nreopen-last-project=false\nautosave=false\n"
                + "".join(s + "\n" for s in settings))
    with open(os.path.join(work, "session.conf"), "w") as f:
        f.write(SESSION_CONF)
    display = 100 + os.getpid() % 100
    xvfb = subprocess.Popen(["Xvfb", f":{display}", "-screen", "0", "1600x1000x24", "-nolisten", "tcp"],
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    env["DISPLAY"] = f":{display}"
    time.sleep(1)
    tcode = subprocess.Popen(["dbus-run-session", "--config-file=" + os.path.join(work, "session.conf"), "--",
                              os.path.join(ROOT, "build", "t-code"), project], cwd=project, env=env,
                             stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
    try:
        pid = None
        mine = ("XDG_RUNTIME_DIR=" + env["XDG_RUNTIME_DIR"]).encode()
        for _ in range(200):
            for p in subprocess.run(["pgrep", "-x", "t-code", "-U", str(os.getuid())], capture_output=True,
                                    text=True).stdout.split():
                try:
                    with open(f"/proc/{p}/environ", "rb") as f:
                        if mine in f.read().split(b"\0"):
                            pid = int(p)
                except OSError:
                    pass
            if pid:
                break
            time.sleep(0.1)
        if not pid:
            raise RuntimeError("t-code did not start")
        sock = os.path.join(env["XDG_RUNTIME_DIR"], f"t-code-{pid}.sock")
        time.sleep(5)
        for path in files:
            send(sock, f"open {path}")
            time.sleep(2)
        time.sleep(wait)
        report = subprocess.run([os.path.join(ROOT, "tools", "proc-report.sh"), "5", str(pid)], capture_output=True,
                                text=True).stdout
        cpu = sorted(cpu_by_program(pid).items(), key=lambda item: -item[1])
        return report + "CPU since start: " + ", ".join(f"{name} {seconds:.1f} s" for name, seconds in cpu) + "\n"
    finally:
        try:
            os.killpg(tcode.pid, signal.SIGTERM)
            tcode.wait(10)
        except (OSError, subprocess.TimeoutExpired):
            os.killpg(tcode.pid, signal.SIGKILL)
        xvfb.terminate()
        shutil.rmtree(work, ignore_errors=True)
        shutil.rmtree(env["XDG_RUNTIME_DIR"], ignore_errors=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("-n", type=int, default=3)
    parser.add_argument("-f", type=int, default=25)
    parser.add_argument("-w", type=int, default=45)
    parser.add_argument("-s", action="append", default=[], metavar="KEY=VALUE")
    parser.add_argument("--in-order", action="store_true")
    parser.add_argument("project")
    parser.add_argument("patterns", nargs="+")
    args = parser.parse_args()
    project = os.path.abspath(os.path.expanduser(args.project))
    files = files_of(project, args.patterns, args.f, args.in_order)
    if not files:
        sys.exit("no files match")
    print(f"{len(files)} files of {project}: {', '.join(os.path.relpath(f, project) for f in files[:6])}"
          + (" ..." if len(files) > 6 else ""))
    for run in range(args.n):
        print(f"== run {run + 1}", flush=True)
        print(run_once(project, files, args.w, args.s), flush=True)


if __name__ == "__main__":
    main()
