#!/usr/bin/env python3
"""Refuses new fixed waits in the tests: run_for(50) before an assertion passes on a fast machine and fails on a
busy one. A test waits for what it needs instead: assert_soon(condition, data) (tests/util.h), or settle()
(tests/whole_window.h) for the window to lay out and draw what changed.

    tools/lint-tests.py            checks tests/*.c and *.h against tests/fixed-waits.txt
    tools/lint-tests.py --update   writes the counts of now there (they may only go down)

A fixed wait is fine where the time itself is meant (a timer under test, something that must not happen): with a
comment on its line that says so. It is fine too as the body of a loop that checks a condition.
tests/fixed-waits.txt holds how many others each file still has.
"""

import glob
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BASELINE = os.path.join(ROOT, "tests", "fixed-waits.txt")
WAIT = re.compile(r"\brun_for\(")
LOOP = re.compile(r"^\s*((for|while) \(.*[^;]|do \{|i\+\+\)|.*;\)( \{)?)$")


def fixed_waits(path):
    """The line numbers of the waits in path that say no reason."""
    with open(path, encoding="utf-8") as f:
        lines = f.read().split("\n")
    found = []
    for i, line in enumerate(lines):
        if not WAIT.search(line) or "void run_for(" in line or "/*" in line or line.lstrip().startswith("*"):
            continue
        if (i and LOOP.match(lines[i - 1])) or line.lstrip().startswith("for ("):
            continue
        found.append(i + 1)
    return found


def read_baseline():
    counts = {}
    with open(BASELINE, encoding="utf-8") as f:
        for line in f:
            if line.strip() and not line.startswith("#"):
                count, name = line.split()
                counts[name] = int(count)
    return counts


def main():
    update = sys.argv[1:] == ["--update"]
    if sys.argv[1:] and not update:
        sys.exit(__doc__)
    now = {}
    for path in sorted(glob.glob(os.path.join(ROOT, "tests", "*.[ch]"))):
        waits = fixed_waits(path)
        if waits:
            now[os.path.relpath(path, ROOT)] = waits
    allowed = read_baseline() if os.path.exists(BASELINE) else {}
    more = {name: waits for name, waits in now.items() if len(waits) > allowed.get(name, 0)}
    if more and (not update or allowed):
        for name, waits in more.items():
            print(f"{name}: {len(waits)} fixed waits, {allowed.get(name, 0)} allowed (tests/fixed-waits.txt); lines "
                  + ", ".join(map(str, waits)))
        print("\nWait with assert_soon(condition, data) or settle(), or say on the line why a fixed time is meant.")
        return 1
    if update:
        with open(BASELINE, "w", encoding="utf-8") as f:
            f.write("# Fixed waits without a reason left in each test file (tools/lint-tests.py); only ever fewer.\n")
            f.writelines(f"{len(waits)} {name}\n" for name, waits in now.items())
        return 0
    if {name: len(waits) for name, waits in now.items()} != allowed:
        print("Fewer fixed waits than tests/fixed-waits.txt says: run tools/lint-tests.py --update")
        return 1
    print(f"{sum(map(len, now.values()))} fixed waits left, none new")
    return 0


if __name__ == "__main__":
    sys.exit(main())
