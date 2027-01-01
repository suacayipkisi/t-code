# Building the packages

The distribution packages are built in containers using `podman` or `docker`. The AUR recipe
builds in an Arch container. Flatpak needs Linux, `flatpak`, `flatpak-builder`, `jq`, and access to
Flathub. Snap needs Linux amd64, Snapcraft 9, and initialized LXD; its fully confined smoke test
requires a native snapd/AppArmor host, not a container.

The shared scripts require Bash 4 or newer; macOS's bundled Bash 3.2 is too old. Flatpak and Snap
builds require Linux even when native distribution packages can use containers.

```sh
packaging/build.sh                 # all formats; requires the tools above
packaging/build.sh aur             # AUR source package
packaging/build.sh fedora44        # the .rpm for Fedora 44 ("fedora" is for 45)
packaging/build.sh appimage        # AppImage (built on Debian 13, tested on Ubuntu 24.04)
packaging/build.sh flatpak         # Flatpak bundle and repository
packaging/build.sh snap            # strict Snap package (Linux amd64 + LXD)
packaging/test.sh                  # all package smoke tests on a prepared Linux host
packaging/test.sh aur flatpak      # choose package tests
```

Artifacts land in `packaging/packages/<format>/`; the release directory contains installable RPM,
Arch, DEB, XBPS, AppImage, Flatpak and Snap files, Snapcraft build/dependency provenance, and a
combined `SHA256SUMS`. The AUR build artifact is validated but is not attached as a release package;
publish the recipe separately to AUR after account/repository setup.
On Fedora, the RPM is built directly with `rpmbuild`; install its build dependencies once with
`sudo dnf install rpm-build dnf-plugins-core && sudo dnf builddep packaging/fedora/t-code-ide.spec`.

`packaging/test.sh` installs each distribution package into a fresh container, resolves its
dependencies, checks installed files and starts t-code under Xvfb with clangd, a project, preview,
and socket interactions. Flatpak smoke installs the bundle in a temporary user installation and
launches it in its real sandbox. The AppImage smoke test runs it in a fresh Ubuntu 24.04 as a
user, with only the display, GL and font libraries every desktop has, and checks that libc, the
graphics drivers and the font stack come from the host. Snap smoke requires a disposable Linux host with strict
confinement and passwordless sudo; it installs the unsigned package and leaves it installed for
inspection. The package build also runs tests that do not need a display.


## Windows

The Windows build is a folder that runs where it is put, and a zip of it. From PowerShell or cmd:

```
packaging\windows\build.cmd          # build\windows\t-code\, its zip and, with Inno Setup 6, the installer
packaging\windows\build.cmd -Dev     # build\windows\t-code-dev\: the dev variant, beside an installed t-code
```

It needs nothing installed first: what is missing it names and, on yes, installs (`-Yes` installs
without asking): [MSYS2](https://www.msys2.org/) with `winget` into `C:\msys64`, the MSYS2 packages
t-code is built with (`pacman`, after it updates MSYS2), and for the installer Inno Setup 6. Then it
runs `packaging/windows/build.sh` in MSYS2's UCRT64 shell, which can also be run there directly
(`packaging/windows/build.sh [--dev]`). `build.cmd` runs `build.ps1` whatever PowerShell's execution
policy is; MSYS2 somewhere else than `C:\msys64`: set `MSYS2_ROOT`.

The dev variant (`make DEV=1`) is named `t-code-dev`: its own settings, plugins and single window
next to an installed T-Code, no update check. It is a folder only: run
`build\windows\t-code-dev\bin\t-code-dev.exe`, and replace the folder to update it.

With Inno Setup 6 installed (`winget install JRSoftware.InnoSetup`)
it also makes `build/windows/t-code-<version>-windows-x86_64-setup.exe` from
`packaging/windows/t-code.iss`. The installer asks whether to install for the user alone (no
administrator) or for everyone; it adds T-Code to the Start menu and to "Open with", and optionally
puts `t-code` on PATH, a desktop shortcut and "Open with T-Code" on folders in Explorer. Uninstalling
takes all of them away again. Its pages are in English or Turkish.

The folder holds `bin/t-code.exe` with the DLLs it loads, GLib's spawn helpers, gdk-pixbuf's
loaders, GTK's settings schemas, the Adwaita icons, t-code's styles, snippets and built-in plugins,
the translations, and the licenses of the MSYS2 packages its files come from (`licenses/`).
git, clangd, gdb, compilers and `sh` are not in it: t-code finds them on PATH, or in MSYS2
(`C:\msys64`) and Git for Windows where they are installed by default.

`build/windows/SHA256SUMS.txt` has the checksums of the zip and the installer just built. A release has
one `SHA256SUMS` for every system's packages: the Packages workflow writes it with the Windows files in it,
then the maintainer signs it (`tools/sign_release.py KEY TAG`), and only then does t-code offer Install.
`packaging/windows/README.txt` goes into the folder (and so into both): the program is not code-signed, and it says what SmartScreen's warning means, how to check a download
against the checksums, what else to install, and where the source is.

Windows Defender scans each DLL the first time it is loaded, so the first start of a freshly
unpacked folder takes about 15 seconds; later ones take a second or two.
