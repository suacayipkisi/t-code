#!/bin/sh
# t-code runs this with the command id ($1). The plugin is C source (the registry takes no
# binaries): it is built with the system's C compiler into t-code's cache, once per version of
# pomodoro.c (its checksum is in the program's name), then the program runs.
set -eu

exe='' libs=''
case "$(uname -s)" in
  MINGW* | MSYS* | CYGWIN*) exe=.exe libs=-lws2_32 ;; # Windows: its sockets are Winsock's
esac

here=$(cd "$(dirname "$0")" && pwd)
dir="${XDG_CACHE_HOME:-$HOME/.cache}/t-code-pomodoro"
sum=$(cksum < "$here/pomodoro.c" | cut -d ' ' -f 1)
program="$dir/pomodoro-$sum$exe"

if [ ! -x "$program" ]; then
  compiler=$(command -v cc || command -v gcc || command -v clang || true)
  if [ -z "$compiler" ]; then
    echo "pomodoro: needs a C compiler (cc, gcc or clang) to build itself once" >&2
    exit 1
  fi
  mkdir -p "$dir"
  # its own temporary name, not one the cleanup below removes: the start program and a command may build
  # at the same time. (With a dot: gcc adds .exe to a name without one.) Windows replaces no program that
  # runs: the other's is as good.
  "$compiler" -std=c11 -O2 -o "$dir/building.$$" "$here/pomodoro.c" $libs
  mv -f "$dir/building.$$" "$program" 2>/dev/null || { rm -f "$dir/building.$$" && [ -x "$program" ]; }
  for old in "$dir"/pomodoro-*; do
    [ "$old" = "$program" ] || rm -f "$old"
  done
fi
# packaging (packaging/windows/build.sh): build only, and say where the program is
if [ "${1:-}" = --build ]; then
  echo "$program"
  exit 0
fi
exec "$program" "$@"
