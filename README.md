# <img src="desktop/io.github.suacayipkisi.tcode.svg" alt="" width="48" align="top"> T-Code

A light C/C++ IDE for Linux and Windows (preview) in one GTK4 window, with a dark look (Dark Classic) and other color themes.

[T-Code Website](https://suacayipkisi.github.io/t-code/) [![Downloads](https://img.shields.io/endpoint?url=https%3A%2F%2Fsuacayipkisi.github.io%2Ft-code%2Fdownloads.json "GitHub releases, the PPA and Copr, counted each day; the Snap Store publishes no download numbers")](tools/downloads.py)

Install on any Linux distribution (x86_64), the right way for it ([what it does](#one-line-any-linux-distribution-x86_64)):

```sh
curl -fsSL https://suacayipkisi.github.io/t-code/install.sh | sh
```

On Windows 10 and 11, download and run
[t-code-0.5.7-preview2-windows-x86_64-setup.exe](https://github.com/suacayipkisi/t-code/releases/download/v0.5.7/t-code-0.5.7-preview2-windows-x86_64-setup.exe)
([what it needs and what is missing](#windows-preview)).

### Jump => [Latest Release v0.5.7](https://github.com/suacayipkisi/t-code/releases/tag/v0.5.7) | [Install](#install) | [Usage](#usage) | [Performance](#performance) | [All features](docs/features.md) | [Theming](docs/theming.md)

![t-code 0.5.2 in the Ayu Dark color theme with the squared look](docs/dark_classic-squared.png)

<sub>t-code 0.5.2: Ayu Dark, squared.</sub>

**New in 0.5.7:** Insane Minimal mode, terminals side by side, and a smoother Windows preview.

- **Insane Minimal mode:** only the tabs, the code and a short status bar that lists the keys useful right now
- Terminals side by side: drag a terminal's tab, or "Terminal: Split Terminal"; closing asks while a program runs in one
- An open file that is renamed or moved keeps its tab with its unsaved text, closing saves what was typed last, and
  a crash's leftovers are offered at the next start
- Wrapping at the ruler column, indent dots, and keys for the last used tab, moving tabs, the hover and the right side
- The whole interface in Turkish: Settings > General > Language (English stays the default)
- **Windows (Preview 2):** git and language servers start without holding the window up, comparisons open in less than
  half the time, Win+arrow snaps the window, and the text follows a screen scale of 125 to 175 %
- Fixes: Tab after Escape no longer inserts the completion, and a plugin's edit right after `open` no longer mixes
  with the file's text

**0.5.6** added a first preview for Windows, Inter as the built-in interface font, a start-up screen, Help > Having a
Problem?, and made big files, comparisons and previews faster.

**0.5.5** added translations (Turkish first), an Interface font setting, Close Project and a new block
comment key, with fixes to updates and menus.

**0.5.4** added updates from inside t-code with signed releases, plugin API 1.3 with web views, new
plugins, and a website with a one-line installer.

**0.5.3** added HTML previews, a plain editor for files alone, language servers that stop while
unused, plugin API 1.2 and brought the AppImage back.

**0.5.2** lowered clangd's memory on C++ projects, made big repositories faster, added structured
logging, editor and dock splits, appearance settings and plugin API 1.1.

**0.4.2** added a much fuller Markdown preview (TeX math, GitHub alerts, emoji, footnotes, mermaid),
images in tabs, a Hierarchy that follows the cursor and an autosave delay setting.

**0.4.0** added multiple cursors, replace across the project, snippets, inlay hints, Outline and call / type
hierarchy, and in git: branches, pull / fetch, stash, line blame and merge conflict buttons; more
language servers (JavaScript / TypeScript, JSON, YAML, Markdown, CMake). 

**0.3.1** added language servers for Python, Go and Rust, plugins, the Problems panel, project tasks, crash recovery and 
Flatpak / Snap / AUR / AppImage packages; 

**0.3** the debugger, quick fixes, folding, sticky scroll and color themes. 

**Next (0.6):** more of Mercurial and Subversion, and project templates.

## What it has

One window, one process (besides its language servers, your shell and plugins): the Files panel,
Source Control, Search and Run and Debug on the left, editor tabs in the middle, your shells as
tabs and the Problems panel at the bottom, Outline, Hierarchy and Testing on the right. Every panel
can be dragged to another dock or into a new one, and every side and the editor area split into as
many docks and tab groups as you like.

- **Editing** without modes, plus multiple cursors, snippets, completion, parameter hints, inlay
  hints, go to definition, references, rename, format, quick fixes (also as buttons on a problem),
  folding, sticky scroll, breadcrumbs, colors by meaning, find and replace, a minimap and the git
  diff gutter; the Outline panel and call / type hierarchy.
- **Debugging** (`F5`) with gdb or lldb-dap (C, C++, Rust), debugpy (Python) and Delve (Go):
  breakpoints (with conditions), logpoints, stepping, variables, watch, call stack, values under the
  pointer, disassembly, a memory view; attaching to a running process, opening a core dump.
- **Build, Run and Test** in the shell: CMake, Meson, Make or a single C/C++ file; Cargo, Go, Node,
  Maven, Gradle, Python and scripts; or your own [project tasks](docs/tasks.md).
- **Testing panel**: CTest and GoogleTest, pytest, go test, cargo test and JUnit; run or debug a single
  test from the panel or the ▶ in the editor gutter.
- **Git**: Source Control panel (commit, push, pull, stage hunks), branches, stash, line blame,
  merge conflict buttons, compare with HEAD or a commit from the file's history, git colors in the
  Files panel, the repositories nested in a project. Mercurial and Subversion repositories work too
  (changes, commits, gutter, blame, history).
- **Search and replace** across files (ripgrep), a split editor, a second window, a native Markdown preview,
  crash recovery, autosave, [plugins](docs/plugins.md) from a registry, a Process Monitor, color themes and Settings.

Everything in detail, with the full key table: **[docs/features.md](docs/features.md)**. Changing the look
(every color and part you can override in `theme.css`, with examples): **[docs/theming.md](docs/theming.md)**.
Translating t-code into another language: **[docs/translating.md](docs/translating.md)**.

### Language servers

Each starts when the first file of its language is shown and stops 30 seconds after the last one
closes (Settings: Language Servers; -1 keeps it running). All but clangd are optional: t-code uses them when they are on `PATH`.

| Files | Server | Install |
|---|---|---|
| C, C++, Objective-C | `clangd` | the package's dependency |
| Python | `pylsp` (also from the project's venv) | `pipx install 'python-lsp-server[all]'`, plus `python-lsp-ruff` for quick fixes |
| Go | `gopls` | `GOTOOLCHAIN=auto go install golang.org/x/tools/gopls@latest` |
| Rust | `rust-analyzer` | `rustup component add rust-analyzer` |
| JavaScript, TypeScript | `typescript-language-server` | `npm install -g typescript-language-server typescript@6` |
| JSON | the JSON language server | `npm install -g vscode-langservers-extracted` |
| YAML | `yaml-language-server` | `npm install -g yaml-language-server` |
| Markdown | `marksman` | your distribution or its GitHub releases |
| CMake | `neocmakelsp` | `cargo install neocmakelsp` |
| Java | `jdtls`, through the Java plugin | install the plugin (Plugins → Browse the Registry… in the menu bar), then **Java: Install Language Server** (needs a JDK 21+) |

**Python: Select Interpreter…**, **Rust: Select Features…** and **Rust: Select Target…** (command
palette) set the project's Python, Cargo features and target for the server and for Build, Run and
Test. The JSON server only validates (no downloads, no formatting) and skips generated or big
files. More in [docs/features.md](docs/features.md#the-editor).

## Install

`t-code --version` prints the installed version.

The packages are named `t-code-ide`; the command stays `t-code` (in the Snap it is `t-code-ide`).

### One line (any Linux distribution, x86_64)

```sh
curl -fsSL https://suacayipkisi.github.io/t-code/install.sh | sh
```

It finds the distribution in `/etc/os-release` and installs the way below that fits it: Copr on Fedora
44, 45 and rawhide and the distributions built on them, the PPA on Ubuntu 26.04 and 26.10, the
release's package on Debian 13, Arch and Void, and the AppImage as `~/.local/bin/t-code` (no root) on
Fedora Atomic (Silverblue, Kinoite, Bazzite, ...) and anywhere else with glibc 2.39 or newer; on other
systems it points to the Snap. A file from the release is installed only when it matches the
release's `SHA256SUMS` and that file carries t-code's release signature (checked with openssl). Every
command run as root is shown before it runs.

To read it first, download it, then run it (`--dry-run` only shows what it would do):

```sh
curl -fsSLO https://suacayipkisi.github.io/t-code/install.sh
less install.sh
sh install.sh --dry-run
sh install.sh
```

### Fedora (Copr)

```sh
sudo dnf copr enable suacayipkisi/t-code-ide
sudo dnf install t-code-ide
```

Fedora 44, 45 and rawhide; updates come with `dnf upgrade`.

### Ubuntu (PPA)

```sh
sudo add-apt-repository ppa:suacayipkisi/t-code-ide
sudo apt install t-code-ide
```

Ubuntu 26.04 and 26.10 (24.04's GtkSourceView is too old).

### Snap

```sh
sudo snap install t-code-ide
sudo snap alias t-code-ide t-code    # optional: run it as t-code
```

The Snap is strictly confined: it bundles its own compiler, clangd, gdb, CMake and Python, and sees
the projects in your home folder.

### Packages ([latest release](https://github.com/suacayipkisi/t-code/releases/tag/v0.5.7), x86_64)

```sh
sudo dnf install ./t-code-ide-0.5.7-1.fc44.x86_64.rpm        # Fedora 44
sudo dnf install ./t-code-ide-0.5.7-1.fc45.x86_64.rpm        # Fedora 45
sudo pacman -U t-code-ide-0.5.7-1-x86_64.pkg.tar.zst         # Arch Linux
sudo apt install ./t-code-ide_0.5.7-1_amd64.deb              # Debian 13 (apt, not dpkg -i: it pulls in clangd and the font)
xbps-rindex -a t-code-ide-0.5.7_1.x86_64.xbps && sudo xbps-install --repository="$PWD" t-code-ide   # Void (or x86_64-musl)
flatpak install --user ./t-code-0.5.7-x86_64.flatpak         # Flatpak
sudo snap install --dangerous ./t-code-ide_0.5.7_amd64.snap  # Snap (strict confinement)
install -Dm755 t-code-0.5.7-x86_64.AppImage ~/.local/bin/t-code  # AppImage (glibc 2.39+: Ubuntu 24.04, Debian 13 and newer)
```

The package manager pulls in clangd, git and the Cascadia Code font (Void has no Cascadia Code:
the system's monospace font is used). The AppImage bundles its libraries and takes clangd, git and the
compilers from the system; it has no HTML preview. Copied to `~/.local/bin/t-code` as above, it is the
`t-code` command like the other packages' (`t-code .`, `t-code --send`, `t-code --preview`); `~/.local/bin`
is on Ubuntu's `PATH` once it exists (log in again after creating it).

**Updates:** when a newer release is out, t-code says so once at start-up (Settings → Check for updates).
Installed from one of these files (an AppImage, or a release `.rpm` / `.pkg.tar.zst` / `.deb` / `.xbps`), its
**Install** button downloads the new one, checks the release's signed `SHA256SUMS`, and replaces the AppImage
or installs the package through `pkexec`; nothing is installed when the signature or checksum does not match.
Installed from Copr, the PPA, the Snap Store or Flatpak, the system's updates bring it; for the first three,
t-code says so only once the repository has the new release.
An AUR recipe is in `packaging/aur/` (`makepkg -si`). The sandboxes' limits: [Flatpak](packaging/flatpak/README.md), [Snap](packaging/snap/README.md).
Building the packages yourself: [docs/packaging.md](docs/packaging.md).

### Windows (preview)

0.5.7 Preview 2, for Windows 10 and 11 (x86_64), from the [latest release](https://github.com/suacayipkisi/t-code/releases/tag/v0.5.7):
`t-code-0.5.7-preview2-windows-x86_64-setup.exe` installs it (for you alone, without an administrator, or for everyone);
`t-code-0.5.7-preview2-windows-x86_64.zip` holds a folder that runs where it is put. `packaging\windows\build.cmd`, run
from PowerShell or cmd, builds both ([docs/packaging.md](docs/packaging.md#windows)). Install `git` (Git for Windows), and `clangd` and
`gdb` for C and C++ (MSYS2's `mingw-w64-ucrt-x86_64-gcc`, `-clang-tools-extra` and `-gdb`, and `make`); Python plugins
need Python. The terminal runs `cmd` (`%COMSPEC%`), or the shell in `SHELL` when t-code is started from Git Bash
or MSYS2.
The Windows build is not code-signed, so Edge may stop the download ("isn't commonly downloaded"): "..." beside
it, "Keep", then "Keep anyway" under the arrow. SmartScreen may say "Windows protected your PC": "More info", then
"Run anyway". [packaging/windows/README.txt](packaging/windows/README.txt), which comes with it, says why and
how to check the download's SHA-256 against the release's `SHA256SUMS`. Missing so far: HTML
previews ("Open in Browser" shows the file) and the plugins' web views; a program debugged with gdb opens in a console
window of its own.

### How the packages are built

The programs in every release are compiled from the source in this repository, at the release's tag, with nothing
added that is not in it. The packages that bring their own libraries and tools (AppImage, Flatpak, Snap, Windows) take
them from Debian, GNOME's Flatpak SDK, Ubuntu and MSYS2, or build them from their projects' own releases. GitHub Actions builds and tests the packages in the open:
[the workflow](.github/workflows/packages.yml) and [its runs, with their logs](https://github.com/suacayipkisi/t-code/actions/workflows/packages.yml).

You can build the same packages yourself from the tag, with the same scripts: `packaging/build.sh` on Linux,
`packaging\windows\build.cmd` on Windows ([docs/packaging.md](docs/packaging.md)). They will work the same, but the files are not
the same byte for byte, so their checksums differ from `SHA256SUMS`.

### From the source

Needs `gcc` 14 (C23), `make` and the GTK4, GtkSourceView 5 (5.16+), json-glib, VTE and md4c
headers (WebKitGTK 6.0's too for HTML previews: without it they are left out; gettext's `msgfmt` for the translations); at run time `clangd`, `git`, the Cascadia Code font, optionally `ripgrep`, `gdb` 14+ (or
`lldb-dap`), `debugpy` and `dlv`.

```sh
sudo dnf install gtk4-devel gtksourceview5-devel json-glib-devel vte291-gtk4-devel md4c-devel webkitgtk6.0-devel gettext
packaging/install.sh      # builds and installs into ~/.local (packaging/uninstall.sh removes it)
```

`make` builds `build/t-code`, `make test` runs the tests, `make install` installs system-wide.
More in [CONTRIBUTING.md](CONTRIBUTING.md).

## Usage

```sh
t-code            # current directory
t-code path/dir
t-code a.c b.c    # open files as tabs
```

The **Keybinds** button in the status bar lists every key, and `Ctrl+Shift+P` finds any command.
The ones to know first:

| Key | Action |
|---|---|
| `Ctrl+P` / `Ctrl+Shift+F` / `Ctrl+Shift+P` | open a file / search all files / command palette |
| `Ctrl+Shift+B` / `Ctrl+F5` / `F5` | build / build and run / debug |
| `F12` / `Shift+F12` / `F2` / `Ctrl+.` | go to definition / references / rename / quick fix |
| `Ctrl+Shift+M` / `Ctrl+Shift+G` | Problems / Source Control |
| `Ctrl+\` / `Ctrl+B` / `Ctrl+Alt+B` / `Ctrl+J` | split the editor / Files panel / right side / shell |
| click / double click a file | open in a temporary tab / keep it open |

The full table: [docs/features.md](docs/features.md#keys).

### Insane Minimal mode from the keyboard

Insane Minimal mode leaves the code, the tabs and a short status bar on the screen. Turn it on with
`Ctrl+Shift+P`, "Change to Insane Minimal Mode" (the same command turns it off). Everything else is a
key away, and the status bar shows the keys that help where you are.

**Between files**

| Key | Action |
|---|---|
| `Ctrl+P` | open a file by typing part of its name |
| `Alt+1` | the file tree |
| `Ctrl+Tab` | the last used tab (again: back) |
| `Alt+,` / `Alt+.` | previous / next tab |
| `Ctrl+W` | close the tab |

**In the file tree**

| Key | Action |
|---|---|
| `j` / `k`, `↓` / `↑` | down / up |
| `g` / `G` | the first / the last row |
| `→` / `←` (or `h`) | open a folder or go into it / close it or go to its parent |
| `Enter` or `l` | open the file; the tree hides and you are in the code |
| `Esc` or `q` | hide the tree, back to the code |
| `a` / `r` / `d` | new file / rename / delete |

**In the code**

| Key | Action |
|---|---|
| `F12` / `Alt+←` | go to definition / back |
| `Ctrl+Shift+.` | go to a symbol in the file |
| `Ctrl+G` / `Ctrl+F` | go to a line / find |
| `Ctrl+Space` | the completion list (typing does not open it in this mode) |
| `Ctrl+.` | quick fix |

**Panels**

| Key | Action |
|---|---|
| `Ctrl+B` / `Ctrl+J` / `Ctrl+Alt+B` | show or hide the left side / the terminal / the right side |
| `Alt+3` / `Alt+2` | go to the terminal / back to the code |
| `Ctrl+Shift+F` / `Ctrl+Shift+M` | search in all files / problems |

A round trip: `Alt+1`, `j` `j` `Enter` opens a file, `F12` follows a name, `Alt+←` comes back,
`Ctrl+Tab` returns to the file before.

## Plugins

Plugins are separate programs, started only when one of their commands runs, so an idle plugin
costs nothing. They live in `~/.config/t-code/plugins/<id>/` with a `plugin.json` manifest and talk
to t-code over `$TCODE_SOCKET`. A plugin runs with your user's rights: install only ones you trust.
**Plugins: Manage Plugins** (command palette, or the Plugins menu in the menu bar) lists them: turn one off, start or stop it, read what
it printed, uninstall it. **Help: Process Monitor** shows what each plugin, language server and terminal
uses (CPU, memory). The manifest, environment and socket protocol:
[docs/plugins.md](docs/plugins.md); examples are in `plugins/builtin/`, written in different languages (Python, Rust, C, C++, Go, JavaScript, Perl) on purpose, to test
that the plugin API works from any of them.

## Creating a Plugin

If you are interested in writing a plugin for t-code, all types of plugins will be gladly accepted. However, you also 
have to consider the main idea of t-code's existence, which is as low resource usage as possible. Because of that I highly 
recommend writing the plugin in the C language, which is the language t-code is written in. You can also use AI. Also, the 
plugin must be safe.

## Contributing

If you want to contribute, all contributions will be gladly accepted. Please read
[`CONTRIBUTING.md`](CONTRIBUTING.md) and open a pull request.  
AI usage is strictly forbidden for contributing anymore. However you can open a discussiın and explain the issue and the 
way to solve which is found with using AI. You can use AI for asking help and template. 

## AI Usage in Project  

Most of the structure and code written with using AI coding agent. Every single line of code is reviewed or currently 
under review. I did not spend enough time to write just myself because I just want an ide that uses not much ram as 
immediately as possible, the editor I used was using too much then I got angry and tada... BUT I will review every 
detail of this project and after than I will continue to add new features as I wish.

## Why You Use An IDE Instead Of Using Just AI

Of course I use AI to write some parts of the stuff. The main idea is not doing the job, the idea is having fun. Think like 
that, your friend is playing a game and you alsa want to play it. Other friend says, "Why would you play the game, just watch 
your friend". And saying that IDE is not necessary is something like that. If I need to write code fast, I probably just use AI. 
-and you can see this IDE is written with AI coding agent mostly because I want to reach result fast-.
However, I do not write code for just doing job. I'm writing code as a hobby, thinking and writing code is fun to me. Also I want to 
learn more and more detail about computers and I want to try how deep can I go. For learning, you need to write code by yourself.
And you can ask why you are not using other popular IDEs. The main reason is the most important property of this IDE, low 
resource usage! Especially RAM usage. The second reason is they are not adding the propertiees that I want. I think waiting them 
to adding new features in their IDE is takes more time than making it myself using AI agent.

## Performance

Measured on Fedora 45 (clangd 23) with the same 25 C files of this repository open, each tab shown
in turn (`tools/measure.sh`; PSS, so the numbers in a row add up). Earlier versions:
[docs/performance.md](docs/performance.md#memory-by-version).

| version (all 25 tabs shown) | editors | t-code window | helpers | clangd | **memory in all** |
|---|---|---:|---|---:|---:|
| 0.5.0 | in the window | 70–76 MB | none | 372–416 MB | **445–495 MB** |
| 0.5.2 | in the window | 73–74 MB | none | 293–294 MB | 366–368 MB |
| **0.5.3** | in the window | **82–83 MB** | the terminal's bash, 19 MB | **285–286 MB** | **385–388 MB** |

RSS, which counts shared libraries in full, for 0.5.3: window 126–127 MB, clangd 332–333 MB.

C++ costs clangd more: on a CMake project of 139 C++ translation units, with 25 of its files opened one
by one and at most five open as in t-code (`tools/clangd-mem.py --project <dir> --open 5`, clangd 23,
three runs), clangd holds 533–564 MB resident (RSS), of which 313 MB is its own data by its
`$/memoryUsage`. t-code restarts a quiet clangd when what it holds beyond its own data grows by
150 MB.

Other languages, 25 files shown one by one in each (`tools/measure-project.py`: t-code on Xvfb drawing
with cairo, where the window is bigger than on Broadway above, so C is measured the same way; PSS, three
runs, Fedora 45):

| project | t-code window | language servers | **memory in all** |
|---|---:|---|---:|
| C (the reference's 25 files) | 120–122 MB | clangd 311–312 MB | **433–434 MB** |
| Python (25 modules of its standard library) | 126 MB | pylsp 222–223 MB, its jedi helper 26 MB | **375–376 MB** |
| mixed (this repository: C, Python, Go) | 118–119 MB | gopls 316–330 MB, clangd 306–309 MB, pylsp 73–74 MB | **833–848 MB** |

A language server stops while none of its files is shown (`server-hidden-seconds`, 120 s by default).
On netdata (C, Python, Go: 8 Python files, then 8 Go files, then 9 C files shown, 180 s after the last;
`tools/measure-project.py --in-order`, three runs, Fedora 45), gopls and pylsp stop while the C files are shown:

| netdata, a C file shown | t-code window | language servers | **memory in all** |
|---|---:|---|---:|
| servers kept running (`-1`) | 111–117 MB | gopls 2382–2853 MB, pylsp 114 MB (jedi helper 21 MB), clangd 41–48 MB | **2683–3141 MB** |
| stopped when hidden (120 s) | 117 MB | clangd 48 MB | **166 MB** |

Java goes through the Java plugin's jdtls (serial collector, 1 GB heap at most): 324–325 MB with a
one-file Maven project once its workspace is built (851 MB on its first import).

clangd gets a file only once its tab is shown, keeps at most five open, runs with one malloc arena
and a 64 KB mmap threshold, and stops when its last file closes; idle, t-code uses no CPU. What
keeps it small and how to measure it yourself: [docs/performance.md](docs/performance.md).

## License

MIT, see [LICENSE](LICENSE). The color themes' and language servers' sources and licenses are in
[THIRD-PARTY.md](THIRD-PARTY.md).

## Contributors

Thanks for all contributers.

- [@suacayipkisi](https://github.com/suacayipkisi) — Creator & Lead Maintainer (Ufuk Deniz Konuk, government name: Abdurrahman Konuk but call me as Ufuk)
