# Performance

How t-code stays light, and how to measure it. The [README](../README.md#performance) has the
latest numbers, [Memory by version](#memory-by-version) the earlier ones and [those on Windows](#on-windows);
[memory.md](memory.md) is the plan
for a report of high memory use.

clangd's share moves a lot between runs (its background index, what it has freed back); the rest
is steady. With 25 tabs open and only one shown, both come to about 60 MB besides clangd: 0.1.1
started micro (about 20 MB) for each tab shown, an editor now costs its file and a few MB in the
window. While idle, t-code uses no CPU: nothing polls, editors redraw only when something changes.

What keeps it small:

- **clangd gets a file once its tab is shown**, and stops 30 seconds after the last C or C++ file
  closes. It keeps at most five files open: the least recently used hidden tab is closed on the
  server (its AST freed) and opened again when you go back to it. What a server frees stays
  resident (fragmented) until it exits, so one that grew 150 MB (or a quarter, if more) above where
  it settled is restarted once files were closed and it has been quiet for 30 seconds.
- **clangd's own flags**: precompiled headers on disk (`--pch-storage=disk`), kept in
  `~/.cache/t-code/preambles` rather than `/tmp` (RAM on many systems, and a killed clangd leaves
  them there), two indexing threads, at most 50 results, and `--malloc-trim` on glibc.
- **clangd runs on a tuned allocator**
  (`GLIBC_TUNABLES=glibc.malloc.arena_max=1:glibc.malloc.mmap_threshold=65536`). clangd's own data
  is a fraction of what it holds: glibc keeps freed memory in an arena per thread, and after a big
  block is freed it moves its mmap threshold up to 32 MB, so later big blocks come from the heap
  and stay taken. On a C++ project with Eigen and 25 files, clangd accounted for 314 MB and held
  1000-1190 MB; one arena and a fixed 64 KB threshold keep it at about 550 MB, at the same speed.
- **Every one of these is a setting** (Settings: C / C++, clangd), with a "Plain clangd" button for
  clangd and glibc as they come.
- **Only what changed goes to clangd** (incremental sync), batched while typing.
- **No browser engine**: the Markdown preview is a text view, not WebKit (which started a web and
  a network process, 150-200 MB, per preview).
- **Freed memory goes back**: t-code calls glibc's `malloc_trim(0)` when a tab closes, a search
  ends and the project changes, and five seconds after start-up or the last tab opened. glibc keeps
  what start-up (the renderer's set-up) and loading files freed: on the desktop (Vulkan) the
  window went from 76 to 39 MB without tabs, from 81-88 to 57-59 MB with 25.
- **The Files panel reads only open folders** and frees a folder's rows when it closes. It does
  not watch build output (`build/`, `target/`, `node_modules/`, `.git/`, `.cache/`), and a burst of
  changes reads a folder once (250 ms). Saving a file reads nothing: only files coming, going or
  being renamed do.

How to measure it yourself (see `tools/`):

```sh
tools/proc-report.sh 10              # the running t-code: processes, memory and CPU by program
tools/headless.sh src/*/*.c          # build/t-code run invisibly with these files, then the same report
tools/measure.sh [-n 3] [tree]       # the table below: the same 25 files, each tab shown, several runs
tools/clangd-mem.py --churn 3        # clangd alone: resident memory vs what it says it uses
make test-asan                       # the tests without GTK under AddressSanitizer, failing on any leak
make test-asan-gtk                   # the GTK tests under AddressSanitizer + UBSan (no leak check)
```

The tests also check memory: `tests/test_lsp.c` opens and closes a file 200 times against a fake
language server and fails if the heap grows by 8 KB (it grows by a few hundred bytes; a leak of 130
bytes a round fails it), and the package tests check that one clangd serves all C/C++ editors with
the arena limit.

## Memory by version

The same 25 C files of this repository open, each tab shown in turn (`tools/measure.sh`; PSS, so the
numbers in a row add up). Fedora 44; 0.5.0 and 0.5.2 on Fedora 45 with clangd 23; 0.5.3 to 0.5.8 measured
again together on Fedora 45 with clangd 23.1.8, three runs of each with clangd's index already built:

| version (all 25 tabs shown) | editors | t-code window | helpers | clangd | **memory in all** |
|---|---|---:|---|---:|---:|
| 0.1.1 (micro) | 25 micro processes, 412 MB | 57 MB | 50, 6 MB | 361 MB | **839 MB** |
| 0.2 (GtkSourceView) | in the window | 83 MB | none | 470 MB | **557 MB** |
| 0.3 | in the window | 70 MB | none | 345–367 MB | **418–442 MB** |
| 0.4.1 | in the window | 70–72 MB | none | 372–392 MB | **445–467 MB** |
| 0.5.0 | in the window | 70–76 MB | none | 372–416 MB | **445–495 MB** |
| 0.5.2 | in the window | 73–74 MB | none | 293–294 MB | 366–368 MB |
| 0.5.3 | in the window | 80–86 MB | the terminal's bash, 19 MB | 304–306 MB | 403–410 MB |
| 0.5.4 | in the window | 79–85 MB | the terminal's bash, 19 MB | 305–306 MB | 404–409 MB |
| 0.5.5 | in the window | 83–86 MB | the terminal's bash, 19 MB | 306–307 MB | 409–412 MB |
| 0.5.6 | in the window | 95–99 MB | the terminal's bash, 19 MB | 305–308 MB | 419–425 MB |
| 0.5.7 | in the window | 96–100 MB | the terminal's bash, 19 MB | 309–311 MB | 424–428 MB |
| **0.5.8** | in the window | **95–99 MB** | the terminal's bash, 19 MB | **307–311 MB** | **421–428 MB** |

The window grew by about 12 MB in 0.5.6 and has stayed there. clangd shows no difference between these
versions; measured earlier, 0.5.3's clangd took 285–286 MB.

### On Windows

The same 25 files, one after another in the same way, on Windows 11 with clangd 23.1.7 and GTK 4.24.2, three runs
of each version. 0.5.6 is the first version for Windows. 0.5.6 and 0.5.7 were built from their tags with the
compiler and libraries of the 0.5.8 build, so only t-code differs. The numbers are private working sets (the
memory in RAM that no other program shares), so a row adds up; they are not PSS and do not compare with the
table above.

| version (all 25 tabs shown) | t-code window | the terminal's shell | clangd | **memory in all** |
|---|---:|---:|---:|---:|
| 0.5.6 | 270–277 MB | 5 MB | 286–387 MB | **561–663 MB** |
| 0.5.7 | 249–258 MB | 5 MB | 303–378 MB | **557–636 MB** |
| **0.5.8** | **254–263 MB** | 5 MB | **296–386 MB** | **557–644 MB** |

The working set, which counts shared libraries in full, for 0.5.8: window 337–349 MB, clangd 338–428 MB.

- **The window is bigger than on Linux** partly because it draws with OpenGL, and the graphics driver keeps
  its memory in the program (here AMD's, on a Radeon 780M). Drawn with the processor instead
  (`GSK_RENDERER=cairo`, one run each) the window takes 153 MB in 0.5.6, 180 MB in 0.5.7 and 178 MB in 0.5.8:
  about 80 MB of 0.5.8's window comes with OpenGL. Another graphics card's driver gives other numbers.
- **clangd moves by about 100 MB between runs** of the same version, so the totals show no difference between
  the three.
- **glibc's settings do not apply**: clangd's tuned allocator, its `--malloc-trim` and t-code's own
  `malloc_trim(0)` (above) are for Linux.

`tools/measure.sh` runs on Linux only. Here each version ran on a desktop of its own that is not shown, with
empty settings, and was measured 25 seconds after the last tab was shown.
