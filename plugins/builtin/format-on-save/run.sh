#!/bin/sh
# t-code runs this with the command id ($1). The plugin is Go source (the registry takes no
# binaries): it is built with the system's go into t-code's cache, once per version of its source
# (the checksum is in the program's name), offline (no dependencies, no toolchain download).
set -eu

exe=
case "$(uname -s)" in
  MINGW* | MSYS* | CYGWIN*)
    exe=.exe # Windows runs no program without it
    # MSYS2's go finds its own files through GOROOT only, which only MSYS2's login shell sets
    if [ -z "${GOROOT:-}" ] && command -v go >/dev/null 2>&1; then
      root="$(dirname "$(command -v go)")/../lib/go"
      if [ -d "$root/src/runtime" ]; then
        GOROOT=$(cd "$root" && pwd -W)
        export GOROOT
      fi
    fi
    ;;
esac

here=$(cd "$(dirname "$0")" && pwd)
dir="${XDG_CACHE_HOME:-$HOME/.cache}/t-code-format-on-save"
sum=$(cat "$here"/*.go "$here/go.mod" | cksum | cut -d ' ' -f 1)
program="$dir/format-on-save-$sum$exe"

if [ ! -x "$program" ]; then
  if ! command -v go >/dev/null 2>&1; then
    echo "format-on-save: needs Go (dnf install golang, apt install golang-go) to build itself once" >&2
    exit 1
  fi
  mkdir -p "$dir"
  # its own temporary name, not one the cleanup below removes: the start program and a command may build
  # at the same time. (With a dot: gcc adds .exe to a name without one.) Windows replaces no program that
  # runs: the other's is as good.
  (cd "$here" && GOTOOLCHAIN=local GOPROXY=off GOFLAGS=-mod=mod CGO_ENABLED=0 \
    go build -trimpath -o "$dir/building.$$" .)
  mv -f "$dir/building.$$" "$program" 2>/dev/null || { rm -f "$dir/building.$$" && [ -x "$program" ]; }
  for old in "$dir"/format-on-save-*; do
    [ "$old" = "$program" ] || rm -f "$old"
  done
fi
# packaging (packaging/windows/build.sh): build only, and say where the program is
if [ "${1:-}" = --build ]; then
  echo "$program"
  exit 0
fi
exec "$program" "$@"
