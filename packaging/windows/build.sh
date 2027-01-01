#!/bin/sh
# t-code for Windows as one folder that runs where it is put: build/windows/t-code, and a zip of it
# beside it. Run it in MSYS2's UCRT64 shell from anywhere: packaging/windows/build.sh
#
# --dev builds the dev variant instead (make DEV=1): build/windows/t-code-dev, a folder of its own that
# runs beside an installed t-code (its own name, settings and plugins), without a zip or an installer.
# From PowerShell or cmd, packaging\windows\build.cmd [-Dev] runs this one and installs what it needs.
#
# The folder is laid out like an installed prefix, which is where GLib, GTK and t-code look for their
# files when they run on Windows (next to bin/, the folder t-code.exe is in):
#
#   bin/        t-code.exe, the DLLs it and its helpers load, GLib's spawn helpers and gdbus.exe,
#               ripgrep (rg.exe) when it is installed
#   lib/        gdk-pixbuf's image loaders and their cache
#   share/      GTK's settings schemas, GtkSourceView's schemas, the Adwaita icons, t-code's styles,
#               snippets and plugins (the compiled ones built: <id>.exe), the translations (t-code's,
#               GTK's, GtkSourceView's, GLib's)
#   README.txt  the SmartScreen warning an unsigned program gets, what else to install, the source
#   licenses/   t-code's, and those of the MSYS2 packages whose files are in the folder
#
# Building it needs go and cargo besides MSYS2's gcc (the built-in plugins). Not in it: git, clangd,
# gdb, compilers and sh. t-code finds them on PATH (MSYS2's, Git for Windows'
# or their own installers), as on Linux.
set -eu

top=$(cd "$(dirname "$0")/../.." && pwd)
cd "$top"
prefix=${MINGW_PREFIX:-/ucrt64}
dev=0
[ "${1:-}" = --dev ] && dev=1
if [ "$dev" = 1 ]; then name=t-code-dev; else name=t-code; fi
out=build/windows/$name
numbers=$(sed -n 's/^VERSION := //p' Makefile)
version=$numbers-preview$(sed -n 's/^WINDOWS_PREVIEW := //p' Makefile)

case "$(uname -s)" in
  MINGW* | MSYS* | CYGWIN*) ;;
  *) echo "build.sh: run this in MSYS2's UCRT64 shell" >&2; exit 1 ;;
esac

echo "Building $name $version"
make -j"${JOBS:-2}" DEV="$dev" "build/$name.exe"
languages=$(sed 's/#.*//' po/LINGUAS)
for l in $languages; do make "build/locale/$l/LC_MESSAGES/t-code.mo"; done

rm -rf "$out"
mkdir -p "$out/bin" "$out/lib" "$out/share" "$out/licenses"

# Programs ---------------------------------------------------------------------------------------------
cp "build/$name.exe" "$out/bin/"
for p in gspawn-win64-helper.exe gspawn-win64-helper-console.exe gdbus.exe rg.exe; do
  if [ -f "$prefix/bin/$p" ]; then
    cp "$prefix/bin/$p" "$out/bin/"
  elif [ "$p" != rg.exe ]; then
    echo "build.sh: $prefix/bin/$p is missing" >&2
    exit 1
  fi
done

loaders=lib/gdk-pixbuf-2.0/2.10.0
mkdir -p "$out/$loaders/loaders"
cp "$prefix/$loaders/loaders/"*.dll "$out/$loaders/loaders/"
cp "$prefix/$loaders/loaders.cache" "$out/$loaders/" # its paths are relative to the folder above bin/

# The DLLs all of them load: the prefix's (ldd also lists Windows' own, which stay out)
for f in "$out"/bin/*.exe "$out/$loaders/loaders/"*.dll; do
  ldd "$f" | sed -n "s|.* => \($prefix/bin/[^ ]*\.dll\) .*|\1|p"
done | sort -u | while read -r dll; do
  cp "$dll" "$out/bin/"
done

# Data -------------------------------------------------------------------------------------------------
mkdir -p "$out/share/glib-2.0/schemas"
cp "$prefix"/share/glib-2.0/schemas/org.gtk.gtk4.*.gschema.xml "$out/share/glib-2.0/schemas/"
glib-compile-schemas "$out/share/glib-2.0/schemas"

mkdir -p "$out/share/icons"
cp -r "$prefix/share/icons/Adwaita" "$out/share/icons/"
mkdir -p "$out/share/icons/hicolor/scalable/apps"
cp "$prefix/share/icons/hicolor/index.theme" "$out/share/icons/hicolor/"
# named as the application's ID, which is the icon's name (the welcome window's, About's); the dev
# variant's is blue, as packaging/install.sh --dev installs it on Linux
if [ "$dev" = 1 ]; then
  sed -e 's/#FFD700/#3794FF/g' -e 's/#CCCCCC/#3794FF/g' desktop/io.github.suacayipkisi.tcode.svg \
    > "$out/share/icons/hicolor/scalable/apps/io.github.suacayipkisi.tcode.Devel.svg"
else
  cp desktop/io.github.suacayipkisi.tcode.svg "$out/share/icons/hicolor/scalable/apps/"
fi

# GtkSourceView keeps its languages, styles and snippets inside its DLL, but checks each file it reads
# against these schemas, which it looks for on disk: without them no language loads (no colors).
for d in language-specs styles snippets; do
  mkdir -p "$out/share/gtksourceview-5/$d"
  cp "$prefix/share/gtksourceview-5/$d"/*.rng "$out/share/gtksourceview-5/$d/"
done
# and the minimap's BuilderBlocks font, which t-code adds itself (src/editor/editorview.c)
cp -r "$prefix/share/gtksourceview-5/fonts" "$out/share/gtksourceview-5/"

mkdir -p "$out/share/$name/styles" "$out/share/$name/snippets" "$out/share/$name/plugins"
cp styles/*.xml "$out/share/$name/styles/"
cp snippets/*.snippets "$out/share/$name/snippets/"
# the built-in plugins without their tests and what building or testing them left
# (one tar: a cp for each file took minutes in MSYS2)
tar -C plugins/builtin --exclude=target --exclude=node_modules --exclude=__pycache__ --exclude=build \
  --exclude='test_*' --exclude='*_test.go' --exclude='*.pyc' -cf - . | tar -C "$out/share/$name/plugins" -xf -

# The built-in plugins written in Go, Rust, C and C++, built now as <id>.exe beside their run.sh: t-code
# runs that in place of run.sh (src/plugins/plugins.c), so they need neither sh nor a compiler. Each
# run.sh --build builds into a cache folder of its own and says where the program is.
cache="$top/build/windows/plugin-cache"
mkdir -p "$cache"
# where go keeps what it built: %LocalAppData% by default, which MSYS2's login shell does not set
GOCACHE=${GOCACHE:-$cache/go}
export GOCACHE
: > "$cache/dlls.txt"
for run in plugins/builtin/*/run.sh; do
  id=$(basename "$(dirname "$run")")
  echo "Building the $id plugin"
  if ! program=$(XDG_CACHE_HOME="$cache" sh "$run" --build); then
    echo "build.sh: the $id plugin did not build (go, cargo and a C/C++ compiler are needed)" >&2
    exit 1
  fi
  program=$(printf '%s\n' "$program" | tail -n 1)
  [ -f "$program" ] || program="$program.exe" # cargo's and the C++ ones' name it without .exe
  cp "$program" "$out/share/$name/plugins/$id/$id.exe"
  # the DLLs it loads (a C++ one: libstdc++'s) beside it: a program looks in its own folder first
  ldd "$out/share/$name/plugins/$id/$id.exe" | sed -n "s|.* => \($prefix/bin/[^ ]*\.dll\) .*|\1|p" |
    while read -r dll; do
      cp "$dll" "$out/share/$name/plugins/$id/"
      echo "$dll" >> "$cache/dlls.txt"
    done
done

for l in $languages; do
  dir="$out/share/locale/$l/LC_MESSAGES"
  mkdir -p "$dir"
  cp "build/locale/$l/LC_MESSAGES/t-code.mo" "$dir/"
  for domain in gtk40 gtksourceview-5 glib20 gdk-pixbuf; do
    if [ -f "$prefix/share/locale/$l/LC_MESSAGES/$domain.mo" ]; then
      cp "$prefix/share/locale/$l/LC_MESSAGES/$domain.mo" "$dir/"
    fi
  done
done

# What to know: the unsigned program's SmartScreen warning, what to install, the source
cp packaging/windows/README.txt "$out/README.txt"

# Licenses: t-code's, and each MSYS2 package's whose file is in the folder ----------------------------
cp LICENSE "$out/licenses/t-code-LICENSE.txt"
cp THIRD-PARTY.md "$out/licenses/t-code-THIRD-PARTY.md"
for f in "$out"/bin/*.dll "$out"/bin/*.exe "$out/$loaders/loaders/"*.dll; do
  case "$f" in */"$name".exe) continue ;; esac
  pacman -Qqo "$prefix/${f#"$out"/}" 2>/dev/null || true
done > "$cache/packages.txt"
# and the built-in plugins' DLLs
sort -u "$cache/dlls.txt" | while read -r dll; do
  pacman -Qqo "$dll" 2>/dev/null || true
done >> "$cache/packages.txt"
sort -u "$cache/packages.txt" | while read -r package; do
  name=${package#"${MINGW_PACKAGE_PREFIX:-mingw-w64-ucrt-x86_64}"-}
  if [ -d "$prefix/share/licenses/$name" ]; then
    cp -r "$prefix/share/licenses/$name" "$out/licenses/"
  fi
  echo "$package $(pacman -Q "$package" | cut -d ' ' -f 2)"
done > "$out/licenses/packages.txt"

# The dev variant ends here: a folder to run, nothing to hand out
if [ "$dev" = 1 ]; then
  echo "Done: $out ($(du -sh "$out" | cut -f 1)): run $out/bin/$name.exe"
  exit 0
fi

# The zip ----------------------------------------------------------------------------------------------
zip="build/windows/t-code-$version-windows-x86_64.zip"
rm -f "$zip"
(cd build/windows && powershell -NoProfile -Command \
  "Compress-Archive -Path 't-code' -DestinationPath 't-code-$version-windows-x86_64.zip'")
echo "Done: $out ($(du -sh "$out" | cut -f 1)), $zip ($(du -sh "$zip" | cut -f 1))"

# The installer, when Inno Setup 6 is installed (winget install JRSoftware.InnoSetup) ---------------
iscc=$(command -v iscc || command -v ISCC || true)
# where winget puts it for the user, and for everyone (cygpath -F: the folders' Windows IDs)
for dir in "$(cygpath -F 28)/Programs/Inno Setup 6" "$(cygpath -F 38)/Inno Setup 6" "$(cygpath -F 42)/Inno Setup 6"; do
  [ -z "$iscc" ] && [ -f "$dir/ISCC.exe" ] && iscc="$dir/ISCC.exe"
done
if [ -n "$iscc" ]; then
  "$iscc" -Q "-DAppVersion=$version" "-DAppNumbers=$numbers" packaging/windows/t-code.iss
  setup="build/windows/t-code-$version-windows-x86_64-setup.exe"
  echo "Done: $setup ($(du -sh "$setup" | cut -f 1))"
else
  echo "No installer: Inno Setup 6 is not installed (winget install JRSoftware.InnoSetup)"
fi

# The checksums of these files alone; a release has one SHA256SUMS of every package (packages.yml)
(cd build/windows && sha256sum t-code-"$version"-windows-x86_64*.zip t-code-"$version"-windows-x86_64*-setup.exe \
  2>/dev/null > SHA256SUMS.txt || true)
echo "Done: build/windows/SHA256SUMS.txt"
