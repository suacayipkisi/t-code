#!/bin/sh
# Installs t-code, the right way for this Linux distribution:
#
#   curl -fsSL https://suacayipkisi.github.io/t-code/install.sh | sh
#   curl -fsSL https://suacayipkisi.github.io/t-code/install.sh | sh -s -- --dry-run
#
#   Fedora 44, 45, rawhide (and   the Copr repository, then dnf install t-code-ide; when Copr fails,
#     derivatives of them)          the release's .rpm for this Fedora (fc44, fc45), with dnf install,
#                                   and the AppImage when the release has none for it
#   Fedora Atomic (Silverblue,    the AppImage: dnf cannot install on an ostree system
#     Kinoite, Bazzite, ...)
#   Ubuntu 26.04, 26.10 (and      the PPA, then apt install t-code-ide
#     derivatives of them)
#   Debian 13                     the release's .deb, with apt install
#   Arch Linux (and derivatives)  the release's .pkg.tar.zst, with pacman -U
#   Void Linux (glibc or musl)    the release's .xbps, with xbps-rindex and xbps-install
#   anything else with glibc      the AppImage, as ~/.local/bin/t-code (no root)
#     2.39 or newer
#
# A file downloaded from the release is installed only when the release's SHA256SUMS carries a valid
# Ed25519 signature (SHA256SUMS.sig) from t-code's release key, written below, and the file matches its
# checksum there; checking it needs openssl 3.0 or newer. Every command run as root is shown before it
# runs. --dry-run shows what would be done and changes nothing.
#
# Written for POSIX sh (dash, busybox ash, bash). Everything is inside main(), called on the last line,
# so a download cut short runs nothing; the commands it runs read nothing from its standard input,
# which is this script when it comes through a pipe.

REPO_URL="https://github.com/suacayipkisi/t-code"
COPR="suacayipkisi/t-code-ide"
PPA="ppa:suacayipkisi/t-code-ide"
PACKAGE="t-code-ide"
# The release key (the one t-code itself checks updates with, src/update/install.h), as a public key file.
RELEASE_KEY="MCowBQYDK2VwAyEAeIMJNb4rBDmJpPNFf1SbCTxs4ajxfV+lzeZ44K1NsGs="

DRY_RUN=0
SUMS_CHECKED=0
VERSION=""
TMP=""

say() { printf '\033[1;34m==>\033[0m %s\n' "$*"; }
warn() { printf '\033[1;33m!!\033[0m  %s\n' "$*" >&2; }
die() {
  printf '\033[1;31mxx\033[0m  %s\n' "$*" >&2
  exit 1
}

usage() {
  cat <<'EOF'
Installs t-code for this Linux distribution.

  install.sh [--dry-run] [--version X.Y.Z]

  --dry-run        show what would be done (the distribution found, the files, the commands); change nothing
  --version X.Y.Z  a given release instead of the latest (only for the files from the release: Copr and
                   the PPA always bring their newest)
EOF
}

# Runs "$@" as root, after showing it: directly as root, else through sudo or doas. Returns its status.
try_root() {
  if [ "$(id -u)" -eq 0 ]; then
    set -- "$@"
  elif command -v sudo >/dev/null 2>&1; then
    set -- sudo "$@"
  elif command -v doas >/dev/null 2>&1; then
    set -- doas "$@"
  else
    die "Root is needed for: $*  (no sudo or doas found; run it as root)"
  fi
  if [ "$DRY_RUN" -eq 1 ]; then
    say "Would run: $*"
    return 0
  fi
  say "Running: $*"
  "$@" </dev/null
}

# try_root, and the script stops when the command fails.
as_root() {
  try_root "$@" || die "Failed: $*"
}

# Shows a step that needs no root; runs it unless this is a dry run.
run() {
  if [ "$DRY_RUN" -eq 1 ]; then
    say "Would run: $*"
    return 0
  fi
  "$@" </dev/null || die "Failed: $*"
}

fetch() { # <url> <file>
  if [ -n "${TCODE_RELEASE_URL:-}" ]; then
    curl -fsSL --retry 2 -o "$2" "$1" </dev/null # tests: a local server
  else
    curl -fsSL --proto '=https' --retry 2 -o "$2" "$1" </dev/null
  fi
}

# The latest release's version, from where releases/latest leads (no API, so no rate limit).
latest_version() {
  url="$(curl -fsSLI -o /dev/null -w '%{url_effective}' "$REPO_URL/releases/latest" </dev/null)" ||
    die "Could not reach $REPO_URL to find the latest release."
  tag="${url##*/}"
  case "$tag" in
  v[0-9]*) printf '%s\n' "${tag#v}" ;;
  *) die "Could not tell the latest release from $url" ;;
  esac
}

release_url() { # <file>
  if [ -n "${TCODE_RELEASE_URL:-}" ]; then # tests: a folder of release files
    printf '%s/%s\n' "$TCODE_RELEASE_URL" "$1"
  else
    printf '%s/releases/download/v%s/%s\n' "$REPO_URL" "$VERSION" "$1"
  fi
}

# glibc's version as a number (2.39 -> 239), or 0 when this is not glibc (musl, or none found).
glibc_number() {
  v="$(getconf GNU_LIBC_VERSION 2>/dev/null)" || v=""
  case "$v" in
  glibc\ [0-9]*.[0-9]*) ;;
  *)
    echo 0
    return
    ;;
  esac
  v="${v#glibc }"
  major="${v%%.*}"
  minor="${v#*.}"
  minor="${minor%%.*}"
  echo $((major * 100 + minor))
}

# A field of /etc/os-release, read in a subshell: the file sets variables of its own (VERSION, NAME)
# that must not replace this script's.
os_field() { # <name>
  (
    # shellcheck disable=SC1091
    . /etc/os-release
    eval "printf '%s' \"\${$1:-}\""
  )
}

has_word() { # <word> <list>
  case " $2 " in
  *" $1 "*) return 0 ;;
  esac
  return 1
}

# The name in SHA256SUMS that starts with <prefix>, ends with <suffix> and has only digits between
# them (the package revision; empty when there is none).
release_file() { # <prefix> <suffix>
  awk -v p="$1" -v s="$2" '{
    n = $2; sub(/^\*/, "", n)
    if (index(n, p) != 1 || length(n) < length(p) + length(s)) next
    if (substr(n, length(n) - length(s) + 1) != s) next
    mid = substr(n, length(p) + 1, length(n) - length(p) - length(s))
    if (mid ~ /^[0-9]*$/) { print n; exit }
  }' "$TMP/SHA256SUMS"
}

sha256_of() { # <file>
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$1" | awk '{print $1}'
  else
    openssl dgst -sha256 -r "$1" | awk '{print $1}'
  fi
}

# Fetches SHA256SUMS and SHA256SUMS.sig and checks the signature against the release key.
check_sums() {
  command -v openssl >/dev/null 2>&1 ||
    die "openssl is not installed: it is needed to check the release's signature before anything is installed. Install openssl (3.0 or newer) and run this again."
  case "$(openssl version 2>/dev/null)" in
  "OpenSSL "[3-9].* | "OpenSSL "[1-9][0-9].*) ;;
  *) die "This openssl ($(openssl version 2>/dev/null)) cannot check Ed25519 signatures: OpenSSL 3.0 or newer is needed." ;;
  esac
  fetch "$(release_url SHA256SUMS)" "$TMP/SHA256SUMS" || die "Could not download the release's SHA256SUMS."
  fetch "$(release_url SHA256SUMS.sig)" "$TMP/SHA256SUMS.sig" ||
    die "The release v$VERSION has no signature (SHA256SUMS.sig) yet: it is added a little after the release is published. Try again later."
  key="${TCODE_RELEASE_KEY:-$RELEASE_KEY}"
  printf '%s\n%s\n%s\n' '-----BEGIN PUBLIC KEY-----' "$key" '-----END PUBLIC KEY-----' >"$TMP/release-key.pem"
  openssl base64 -d -A -in "$TMP/SHA256SUMS.sig" -out "$TMP/SHA256SUMS.sig.bin" 2>/dev/null ||
    die "The release's SHA256SUMS.sig is not a signature."
  if ! openssl pkeyutl -verify -pubin -inkey "$TMP/release-key.pem" -rawin -in "$TMP/SHA256SUMS" \
    -sigfile "$TMP/SHA256SUMS.sig.bin" >/dev/null 2>&1; then
    die "The release's SHA256SUMS is not signed with t-code's release key: nothing was installed."
  fi
  say "SHA256SUMS of v$VERSION: signed with t-code's release key."
  SUMS_CHECKED=1
}

# Downloads a file of the release into $TMP after checking the signed checksums; prints its path.
download() { # <prefix> <suffix>
  name="$(release_file "$1" "$2")"
  [ -n "$name" ] || die "The release v$VERSION has no file $1…$2."
  want="$(awk -v n="$name" '{m = $2; sub(/^\*/, "", m); if (m == n) { print $1; exit }}' "$TMP/SHA256SUMS")"
  if [ "$DRY_RUN" -eq 1 ]; then
    say "Would download $(release_url "$name") (sha256 $want)" >&2
  else
    say "Downloading $name" >&2
    fetch "$(release_url "$name")" "$TMP/$name" || die "Could not download $(release_url "$name")"
    got="$(sha256_of "$TMP/$name")"
    [ "$got" = "$want" ] || die "$name does not match the signed checksum: nothing was installed."
    say "$name matches the signed checksum." >&2
    chmod 644 "$TMP/$name" # apt reads it as its own unprivileged user
  fi
  printf '%s\n' "$TMP/$name"
}

need_release() {
  [ "$SUMS_CHECKED" -eq 0 ] || return 0 # a second way after a first one found nothing for this system
  [ -n "$VERSION" ] || VERSION="$(latest_version)"
  say "Release: v$VERSION"
  check_sums
}

# From the Copr repository; fails (status 1) when a step does, the repository switched off again if it
# was switched on here, so a broken one does not stay in dnf's way.
install_copr() {
  if ! dnf copr --help >/dev/null 2>&1; then
    try_root dnf install -y 'dnf-command(copr)' || return 1
  fi
  try_root dnf copr enable -y "$COPR" || return 1
  if ! try_root dnf install -y "$PACKAGE"; then
    try_root dnf copr disable -y "$COPR" || warn "Could not switch $COPR off again: sudo dnf copr disable $COPR"
    return 1
  fi
}

# The release's .rpm for Fedora <number> (fc44, fc45, ...); fails (status 1) when the release has none.
install_fedora_rpm() { # <number>
  need_release
  [ -n "$(release_file "$PACKAGE-$VERSION-" ".fc$1.x86_64.rpm")" ] || return 1
  file="$(download "$PACKAGE-$VERSION-" ".fc$1.x86_64.rpm")" || exit 1
  as_root dnf install -y "$file"
}

# The Fedora release this system is built on (44 for Fedora 44 and for a derivative of it), or 0.
fedora_number() {
  n="$(rpm -E %fedora 2>/dev/null </dev/null)" || n=""
  case "$n" in
  '' | *[!0-9]*) [ "$ID" = fedora ] && n="${VERSION_ID:-}" ;;
  esac
  case "$n" in
  '' | *[!0-9]*) echo 0 ;;
  *) echo "$n" ;;
  esac
}

install_ppa() {
  if ! command -v add-apt-repository >/dev/null 2>&1; then
    as_root apt-get update
    as_root env DEBIAN_FRONTEND=noninteractive apt-get install -y software-properties-common
  fi
  as_root add-apt-repository -y "$PPA"
  as_root env DEBIAN_FRONTEND=noninteractive apt-get install -y "$PACKAGE"
}

install_deb() {
  need_release
  file="$(download "${PACKAGE}_$VERSION-" "_amd64.deb")" || exit 1
  as_root apt-get update
  as_root env DEBIAN_FRONTEND=noninteractive apt-get install -y "$file"
}

install_arch() {
  need_release
  file="$(download "$PACKAGE-$VERSION-" "-x86_64.pkg.tar.zst")" || exit 1
  as_root pacman -U --noconfirm --needed "$file"
}

install_void() { # <suffix>
  need_release
  file="$(download "$PACKAGE-${VERSION}_" "$1")" || exit 1
  run xbps-rindex -a "$file"
  as_root xbps-install -Sy --repository="$TMP" "$PACKAGE"
}

install_appimage() {
  need_release
  file="$(download "t-code-$VERSION-x86_64.AppImage" "")" || exit 1
  bin="${XDG_BIN_HOME:-$HOME/.local/bin}"
  run mkdir -p "$bin"
  run install -m 755 "$file" "$bin/t-code"
  [ "$DRY_RUN" -eq 1 ] || say "Installed $bin/t-code (v$VERSION)."
  case ":$PATH:" in
  *":$bin:"*) ;;
  *) warn "$bin is not in PATH: add it (export PATH=\"$bin:\$PATH\" in your shell's profile) to run t-code." ;;
  esac
  if ! command -v fusermount >/dev/null 2>&1 && ! command -v fusermount3 >/dev/null 2>&1; then
    warn "FUSE was not found: if t-code does not start, install fuse, or run it with APPIMAGE_EXTRACT_AND_RUN=1."
  fi
}

suggest_snap() { # <why>
  warn "$1"
  warn "t-code's Snap runs on most distributions:  sudo snap install t-code-ide"
  warn "(snapd first, if it is not installed: https://snapcraft.io/docs/installing-snapd), or build it from source: $REPO_URL#build-from-source"
  exit 1
}

main() {
  while [ $# -gt 0 ]; do
    case "$1" in
    --dry-run | -n) DRY_RUN=1 ;;
    --version)
      [ $# -ge 2 ] || die "--version needs a version, such as 0.5.4"
      VERSION="${2#v}"
      shift
      ;;
    --version=*)
      VERSION="${1#--version=}"
      VERSION="${VERSION#v}"
      ;;
    -h | --help)
      usage
      exit 0
      ;;
    *)
      usage >&2
      die "Unknown option: $1"
      ;;
    esac
    shift
  done

  [ "$(uname -s)" = Linux ] || die "t-code runs on Linux only."
  machine="$(uname -m)"
  [ "$machine" = x86_64 ] || die "t-code's packages are for x86_64; this machine is $machine. Build it from source: $REPO_URL#build-from-source"
  command -v curl >/dev/null 2>&1 || die "curl is needed."

  [ -r /etc/os-release ] || suggest_snap "No /etc/os-release: the distribution is unknown."
  ID="$(os_field ID)"
  VERSION_ID="$(os_field VERSION_ID)"
  CODENAME="$(os_field UBUNTU_CODENAME)"
  [ -n "$CODENAME" ] || CODENAME="$(os_field VERSION_CODENAME)"
  like="$ID $(os_field ID_LIKE)"
  glibc="$(glibc_number)"

  TMP="$(mktemp -d 2>/dev/null || mktemp -d -t t-code-install)" || die "Could not make a temporary folder."
  chmod 755 "$TMP"
  trap 'rm -rf "$TMP"' EXIT
  trap 'exit 130' INT TERM

  [ "$DRY_RUN" -eq 0 ] || say "Dry run: nothing is changed."
  name="$(os_field PRETTY_NAME)"
  [ -n "$name" ] || name="$ID"
  fedora=0
  if [ "$ID" = fedora ] || has_word fedora "$like"; then
    fedora="$(fedora_number)"
    if [ -e /run/ostree-booted ]; then
      say "$name: an atomic (ostree) system, where dnf cannot install: the AppImage, into your home folder (no root)"
      warn "To layer the Copr package instead: add the $COPR repository file to /etc/yum.repos.d, then sudo rpm-ostree install $PACKAGE and reboot."
      install_appimage
      return
    fi
    base=""
    [ "$ID" = fedora ] || base=" (Fedora $fedora)"
    if [ "$fedora" -ge 44 ] || [ "$(os_field REDHAT_SUPPORT_PRODUCT_VERSION)" = rawhide ]; then
      say "$name$base: from the Copr repository $COPR"
      install_copr && return
      warn "Installing from Copr failed: the release's .rpm for Fedora $fedora instead."
    fi
    if [ "$fedora" -gt 0 ]; then
      say "$name$base: the release's .rpm for Fedora $fedora"
      install_fedora_rpm "$fedora" && return
      warn "The release v$VERSION has no .rpm for Fedora $fedora."
    fi
  fi
  if has_word ubuntu "$like" || [ "$ID" = ubuntu ]; then
    case "$CODENAME" in
    resolute | stonking)
      say "$name: from the PPA $PPA"
      install_ppa
      return
      ;;
    esac
  elif [ "$ID" = debian ] && [ "${VERSION_ID:-}" = 13 ]; then
    say "$name: the release's .deb"
    install_deb
    return
  fi
  if [ "$ID" = arch ] || has_word arch "$like"; then
    say "$name: the release's Arch package"
    install_arch
    return
  fi
  if [ "$ID" = void ]; then
    if [ "$glibc" -gt 0 ]; then
      say "$name (glibc): the release's .xbps"
      install_void ".x86_64.xbps"
    else
      say "$name (musl): the release's .xbps"
      install_void ".x86_64-musl.xbps"
    fi
    return
  fi
  if [ "$glibc" -ge 239 ]; then
    say "$name, glibc $((glibc / 100)).$((glibc % 100)): the AppImage, into your home folder (no root)"
    install_appimage
    return
  fi
  if [ "$glibc" -eq 0 ]; then
    suggest_snap "$name: no glibc found (musl?); the AppImage needs glibc 2.39 or newer."
  fi
  suggest_snap "$name: glibc $((glibc / 100)).$((glibc % 100)) is older than the 2.39 the AppImage needs."
}

main "$@"
