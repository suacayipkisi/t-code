#!/bin/sh
# t-code runs this with the command id ($1). The plugin is C++ source (the registry takes no
# binaries): it is built with the system's C++ compiler into t-code's cache, once per version of
# word_count.cpp (its checksum is in the program's name), then the program runs.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
dir="${XDG_CACHE_HOME:-$HOME/.cache}/t-code-word-count"
sum=$(cksum < "$here/word_count.cpp" | cut -d ' ' -f 1)
program="$dir/word-count-$sum"

if [ ! -x "$program" ]; then
  compiler=$(command -v c++ || command -v g++ || command -v clang++ || true)
  if [ -z "$compiler" ]; then
    echo "word-count: needs a C++ compiler (g++ or clang++) to build itself once" >&2
    exit 1
  fi
  mkdir -p "$dir"
  # its own temporary name, not one the cleanup below removes: the start program and a command may build
  # at the same time. (With a dot: gcc adds .exe to a name without one.) Windows replaces no program that
  # runs: the other's is as good.
  libs=
  case "$(uname -s)" in MINGW* | MSYS* | CYGWIN*) libs=-lws2_32 ;; esac # Windows: Winsock
  "$compiler" -std=c++17 -O2 -o "$dir/building.$$" "$here/word_count.cpp" $libs
  mv -f "$dir/building.$$" "$program" 2>/dev/null || { rm -f "$dir/building.$$" && [ -x "$program" ]; }
  for old in "$dir"/word-count-*; do
    [ "$old" = "$program" ] || rm -f "$old"
  done
fi
# packaging (packaging/windows/build.sh): build only, and say where the program is
if [ "${1:-}" = --build ]; then
  echo "$program"
  exit 0
fi
exec "$program" "$@"
