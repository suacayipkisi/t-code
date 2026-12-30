#!/usr/bin/env python3
"""How smooth scrolling is on this screen, with your own hand: the minimap on, off, off, on.

  tools/measure-scroll.py        (about a minute; needs a desktop session)

Opens build/t-code in a window of its own with a copy of your settings.ini in a temporary folder (your settings,
session and open windows are not touched), and a 24,600-line C++ file made of t-code's sources. Its status bar says
when to scroll. No language server runs. Prints each round's frame times ("_frames", src/window/frames.h).
"""
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LINES = 24600
ROUNDS = [True, False, False, True]  # in this order, so that a slow drift hits both the same
SECONDS = float(os.environ.get("ROUND_SECONDS", 9))
PAUSE = 3


class Control:
    """One connection to t-code's control socket (docs/plugins.md): a request, its one answer line."""

    def __init__(self, path):
        self.socket = socket.socket(socket.AF_UNIX)
        self.socket.settimeout(5)
        self.socket.connect(path)
        self.answers = self.socket.makefile("r")
        self.send("hello tapi_1")

    def send(self, text):
        self.socket.sendall(text.encode() + b"\0")
        answer = self.answers.readline().strip("\n\0")
        if not answer.startswith("ok"):
            sys.exit(f"t-code answered {text!r} with {answer!r}")
        return answer


def set_keys(text, **values):
    """settings.ini with these keys, where they are now or at the end of [settings]."""
    for name, value in values.items():
        key = name.replace("_", "-")
        text, n = re.subn(rf"(?m)^{key}=.*$", f"{key}={value}", text)
        if not n:
            text = text.replace("[settings]\n", f"[settings]\n{key}={value}\n", 1)
    return text


def main():
    work = Path(tempfile.mkdtemp(prefix="t-code-scroll-"))
    config = work / "config/t-code"
    config.mkdir(parents=True)
    own = Path(os.environ.get("XDG_CONFIG_HOME", Path.home() / ".config")) / "t-code/settings.ini"
    settings = own.read_text() if own.exists() else "[settings]\n"
    settings = set_keys(settings, minimap="true", autosave="false", check_updates="false", minimal="false",
                        language_servers_off="clangd;")
    (config / "settings.ini").write_text(settings)
    # GTK's compiled shaders: with an empty cache each one is compiled when first drawn, a 50-90 ms frame of its own
    shaders = Path(os.environ.get("XDG_CACHE_HOME", Path.home() / ".cache")) / "gtk-4.0"
    if shaders.is_dir():
        shutil.copytree(shaders, work / "cache/gtk-4.0")
    project = work / "project"
    project.mkdir()
    lines = [l for f in sorted((ROOT / "src").rglob("*.c")) for l in f.read_text().splitlines()][:LINES]
    (project / "big.cpp").write_text("\n".join(lines) + "\n")

    env = dict(os.environ, XDG_CONFIG_HOME=str(work / "config"), XDG_STATE_HOME=str(work / "state"),
               XDG_CACHE_HOME=str(work / "cache"), XDG_DATA_HOME=str(work / "data"), TCODE_DEV="1")
    log = open(work / "log", "w")
    tcode = subprocess.Popen([ROOT / "build/t-code", project, project / "big.cpp"], env=env, stdout=log, stderr=log)
    path = f"{os.environ['XDG_RUNTIME_DIR']}/t-code-{tcode.pid}.sock"
    try:
        for _ in range(100):
            if os.path.exists(path) or tcode.poll() is not None:
                break
            time.sleep(0.1)
        time.sleep(4)  # the file loaded and colored, start-up over
        control = Control(path)
        print(f"{'minimap':8} {'frames':>6}  {'work p50/p95/p99/max':>24}  {'interval p50/p95/p99/max':>26}")
        for i, minimap in enumerate(ROUNDS):
            settings = set_keys(settings, minimap="true" if minimap else "false")
            (config / "settings.ini").write_text(settings)
            for left in range(PAUSE, 0, -1):
                control.send(f"say Round {i + 1} of {len(ROUNDS)}: scroll in {left}...")
                time.sleep(1)
            control.send(f"say Round {i + 1} of {len(ROUNDS)}: SCROLL up and down, slow and fast")
            control.send("_frames start")
            time.sleep(SECONDS)
            answer = control.send("_frames stop")
            v = dict(re.findall(r"(\w+)=([\d.]+)", answer))
            row = lambda kind: " / ".join(v.get(f"{kind}_{p}", "-") for p in ("p50", "p95", "p99", "max"))
            print(f"{'on' if minimap else 'off':8} {v.get('frames', '0'):>6}  {row('work'):>24}  {row('interval'):>26}",
                  flush=True)
        control.send("say Done, thank you")
        time.sleep(1)
    finally:
        if tcode.poll() is None:
            tcode.send_signal(signal.SIGTERM)
            try:
                tcode.wait(5)
            except subprocess.TimeoutExpired:
                tcode.kill()
        log.close()
        problems = [l for l in (work / "log").read_text().splitlines() if "WARNING" in l or "CRITICAL" in l]
        print("\n".join(problems[:5]), end="\n" if problems else "")
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
