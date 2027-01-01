#!/bin/bash
# Real-use scenarios: build/t-code runs on a virtual X screen (Xvfb) and gets real key presses and
# mouse clicks from xdotool, as a user would give them. What happened is checked on disk (the files,
# git) and through the control socket (t-code --send get-file / get-text); at the end the window is
# closed with its title bar's close button, and t-code's log file must hold no warning (notes are fine).
#   tests/scenarios.sh            (needs Xvfb, xdotool, git, dbus-run-session, python3)
# Everything runs in a temporary HOME: the user's settings, session and log are never touched.
set -uo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
for tool in Xvfb xdotool git dbus-run-session python3 pgrep; do
  command -v "$tool" >/dev/null || { echo "1..0 # SKIP $tool is not installed"; exit 0; }
done
[[ -x "$root/build/t-code" ]] || make -C "$root" >/dev/null

work=$(mktemp -d)
export LANGUAGE=en # t-code follows the desktop's language
export HOME="$work/home" XDG_CONFIG_HOME="$work/home/.config" XDG_STATE_HOME="$work/home/.local/state"
export XDG_CACHE_HOME="$work/home/.cache" XDG_DATA_HOME="$work/home/.local/share" XDG_RUNTIME_DIR="$work/run"
mkdir -p "$XDG_CONFIG_HOME/t-code" "$XDG_RUNTIME_DIR" && chmod 700 "$XDG_RUNTIME_DIR"
printf '[settings]\ncheck-updates=false\nreopen-last-project=false\nautosave=false\n' > "$XDG_CONFIG_HOME/t-code/session.ini"
log="$XDG_STATE_HOME/t-code/t-code.log"

# The project: a C file, a header and a Markdown file in a git repository with one commit.
project="$work/project"
mkdir -p "$project"
printf '#include "util.h"\n\nint main(void)\n{\n  return twice(1);\n}\n' > "$project/main.c"
printf 'static inline int twice(int x) { return 2 * x; }\n' > "$project/util.h"
printf '# Notes\n\nSome *text*.\n' > "$project/notes.md"
git -C "$project" init -q -b main
git -C "$project" -c user.name=t -c user.email=t@t add -A
git -C "$project" -c user.name=t -c user.email=t@t commit -qm first

display=$((100 + RANDOM % 100))
Xvfb ":$display" -screen 0 1600x1000x24 -nolisten tcp >/dev/null 2>&1 &
xvfb=$!
export DISPLAY=":$display"
# As tools/headless.sh: a private D-Bus session that starts no services, and no portals.
cat > "$work/session.conf" <<'CONF'
<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig>
  <type>session</type>
  <listen>unix:tmpdir=/tmp</listen>
  <auth>EXTERNAL</auth>
  <policy context="default">
    <allow send_destination="*" eavesdrop="true"/>
    <allow eavesdrop="true"/>
    <allow own="*"/>
  </policy>
</busconfig>
CONF
cleanup() {
  [[ -n "${tcode:-}" ]] && kill -TERM "$tcode" 2>/dev/null
  sleep 0.5
  kill "$xvfb" 2>/dev/null
  rm -rf "$work"
}
trap cleanup EXIT
sleep 1

n=0 failed=0
ok() { n=$((n + 1)); echo "ok $n $1"; }
not_ok() { n=$((n + 1)); failed=$((failed + 1)); echo "not ok $n $1"; [[ -n "${2:-}" ]] && sed 's/^/# /' <<< "$2"; }
check() { # <name> <command...>
  local name=$1
  shift
  if "$@"; then ok "$name"; else not_ok "$name"; fi
}
# Runs a command until it succeeds, for up to 5 seconds.
eventually() {
  for _ in $(seq 50); do "$@" && return 0; sleep 0.1; done
  return 1
}
# One request over the control socket, ended with a NUL (the text may hold line breaks); prints the
# answer (get-file, get-project, get-text) without its line break. t-code --send does not read one.
send() {
  python3 -c '
import socket, sys
s = socket.socket(socket.AF_UNIX)
s.connect(sys.argv[1])
s.sendall(sys.argv[2].encode() + b"\0")
s.settimeout(0.3)
out = b""
try:
    while chunk := s.recv(65536):
        out += chunk
except socket.timeout:
    pass
sys.stdout.write(out.decode().rstrip("\n\0"))
' "$XDG_RUNTIME_DIR/t-code-$tcode.sock" "$*"
}
keys() { xdotool key --clearmodifiers --delay 60 "$@"; sleep 0.3; }
type_text() { xdotool type --clearmodifiers --delay 30 "$1"; sleep 0.3; }
file_has() { grep -qF -- "$2" "$1"; }
current_is() { [[ "$(send get-file)" == "$1" ]]; }

(cd "$project" && GDK_BACKEND=x11 GDK_DEBUG=no-portals GTK_USE_PORTAL=0 GTK_A11Y=none \
  exec dbus-run-session --config-file="$work/session.conf" -- "$root/build/t-code" "$project") \
  > "$work/stderr.log" 2>&1 &
for _ in $(seq 100); do
  tcode=$(pgrep -n -x t-code -U "$(id -u)" || true)
  [[ -n "$tcode" ]] && grep -qa "XDG_RUNTIME_DIR=$XDG_RUNTIME_DIR" "/proc/$tcode/environ" 2>/dev/null && break
  tcode=
  sleep 0.1
done
[[ -n "$tcode" ]] || { echo "Bail out! t-code did not start"; cat "$work/stderr.log"; exit 1; }
# The start-up screen (window/splash.c) is a small window of its own, named t-code, shown while the first
# window is built; it goes once that window has drawn a frame. The scenarios need the project's window,
# so it is the first visible window with another name, looked for every 50 ms for up to 15 seconds.
splash= window=
for _ in $(seq 300); do
  for w in $(xdotool search --onlyvisible --pid "$tcode" 2>/dev/null); do
    if [[ "$(xdotool getwindowname "$w" 2>/dev/null)" == t-code ]]; then splash=$w; else window=$w; fi
  done
  [[ -n "$window" ]] && break
  sleep 0.05
done
[[ -n "$window" ]] || { echo "Bail out! t-code showed no project window"; cat "$work/stderr.log"; exit 1; }
splash_gone() { ! xdotool search --all --onlyvisible --pid "$tcode" --name '^t-code$' >/dev/null 2>&1; }
check "the start-up screen shows before the window" test -n "$splash"
check "the start-up screen goes once the window is shown" eventually splash_gone
xdotool windowsize "$window" 1400 900 windowmove "$window" 0 0 windowfocus --sync "$window"
sleep 1
check "the window opens and its socket answers" eventually test -n "$(send get-project)"

# Go to File: Ctrl+P, the name, Enter.
keys ctrl+p
type_text "main.c"
keys Return
check "Ctrl+P opens main.c" eventually current_is "$project/main.c"

# A click into the text, typing at the end, Ctrl+S.
eval "$(xdotool getwindowgeometry --shell "$window")"
xdotool mousemove --window "$window" $((WIDTH / 2)) $((HEIGHT / 3)) click 1
sleep 0.3
keys ctrl+End
type_text "/* typed */"
keys ctrl+s
check "typing after a click is saved by Ctrl+S" eventually file_has "$project/main.c" "/* typed */"

# Multiple cursors: Ctrl+D twice on "twice" takes both, typing replaces both; Ctrl+Z undoes it.
send "replace-all int twice(int x);
int y = twice(2);
"
keys ctrl+Home Right Right Right Right Right
keys ctrl+d ctrl+d
type_text "half"
keys ctrl+s
check "Ctrl+D Ctrl+D and typing change both names" \
  eventually file_has "$project/main.c" "int y = half(2);"
check "  ... and the first one too" file_has "$project/main.c" "int half(int x);"
keys Escape ctrl+z ctrl+s
check "Ctrl+Z takes the change back" eventually file_has "$project/main.c" "int y = twice(2);"

# The command palette: Split Editor opens an empty right side, Ctrl+P puts a file there, Ctrl+W
# closes it and the side goes, back to main.c.
keys ctrl+shift+p
type_text "Split Editor"
keys Return
sleep 0.5
keys ctrl+p
type_text "util.h"
keys Return
check "a file opened after Split Editor goes to the new side" eventually current_is "$project/util.h"
keys ctrl+w
check "  ... and Ctrl+W closes it, back to main.c" eventually current_is "$project/main.c"

# Tabs: two more files, Ctrl+PageDown through them, Ctrl+W closes one.
send "open $project/util.h"
send "open $project/notes.md"
check "files opened over the socket" eventually current_is "$project/notes.md"
keys ctrl+Next
sleep 0.3
before=$(send get-file)
check "Ctrl+PageDown goes to another tab" test "$before" != "$project/notes.md"
keys ctrl+w
sleep 0.5
check "Ctrl+W closes the current tab" test "$(send get-file)" != "$before"

# Settings open with Ctrl+, and close with Escape.
keys ctrl+comma
sleep 1
settings=$(xdotool search --onlyvisible --pid "$tcode" | wc -l)
keys Escape
sleep 0.5
check "Ctrl+, opens Settings and Escape closes it" \
  test "$settings" -gt "$(xdotool search --onlyvisible --pid "$tcode" | wc -l)"
xdotool windowfocus --sync "$window"

# Completion (clangd): Enter starts a new line even with the list open, Tab takes the proposal.
if command -v clangd >/dev/null; then
  send "open $project/main.c"
  eventually current_is "$project/main.c"
  send "replace-all int alphabetical_order;
int f(void)
{
  return alph"
  sleep 3
  keys ctrl+End ctrl+space
  sleep 2
  keys Return
  text=$(send get-text)
  check "Enter with completions shown starts a new line" \
    test "${text%%$'\n'*}" != "" -a "${text/return alph$'\n'/}" != "$text"
  type_text "alph"
  keys ctrl+space
  sleep 2
  keys Tab
  text=$(send get-text)
  check "  ... and Tab takes the completion" test "${text##*$'\n'}" == "  alphabetical_order"
  send "replace-all #include \"util.h\"

int main(void)
{
  return twice(1);
}
"
  send save
  eventually file_has "$project/main.c" "twice(1)"
fi

# Git: stash a change through the palette, then pop it back.
send "open $project/main.c"
eventually current_is "$project/main.c"
send "append // stash me"
send save
eventually file_has "$project/main.c" "// stash me"
keys ctrl+shift+p
type_text "Git: Stash"
keys Return
sleep 0.5
type_text "work in progress"
keys Return
check "Git: Stash puts the change aside" eventually test -n "$(git -C "$project" stash list)"
check "  ... and the file is back as committed" eventually bash -c "! grep -q 'stash me' '$project/main.c'"
keys ctrl+shift+p
type_text "Git: Pop Stash"
keys Return
sleep 1
keys Return
check "Git: Pop Stash brings it back" eventually file_has "$project/main.c" "// stash me"
check "  ... and the stash is gone" eventually test -z "$(git -C "$project" stash list)"

# t-code --send (what a debug build ends with) is no run of its own in the log.
TCODE_SOCKET="$XDG_RUNTIME_DIR/t-code-$tcode.sock" "$root/build/t-code" --send "say from the shell"

# The title bar's close button (top right) closes the window and t-code quits.
eval "$(xdotool getwindowgeometry --shell "$window")"
xdotool mousemove --window "$window" $((WIDTH - 22)) 20 click 1
gone() { ! kill -0 "$tcode" 2>/dev/null; }
if eventually gone; then
  ok "the title bar's close button quits t-code"
else
  not_ok "the title bar's close button quits t-code"
  kill -TERM "$tcode"
  eventually gone
fi
tcode=

# Nothing went wrong on the way: besides this run's start and quit lines, the log holds only notes
# ("MESSAGE": a server started, the login shell's PATH), no warning or worse (nor the further lines of
# one, a server's last output). stderr goes to the log too: the graphics driver's own lines (Mesa on
# Xvfb, which has no DRI3, and its "Note: ... enable DRI3" line) are not t-code's.
problems=$(grep -v -e '^===' -e '^[0-9:.]* [A-Za-z-]*MESSAGE: ' -e '^MESA' -e '^Note: you can probably enable DRI3' "$log" 2>/dev/null)
if [[ -z "$problems" ]]; then
  ok "t-code logged no warning"
else
  not_ok "t-code logged no warning" "$(head -20 <<< "$problems")"
fi
check "the log says t-code quit cleanly" grep -q '^=== quit' "$log"
check "  ... and holds one run: t-code --send wrote none" test "$(grep -c '^=== 20' "$log")" -eq 1

# The dock's "New Window" (--new-window) after every window closed brings the last project back, and with
# that one open it asks for a folder.
start_another() { # <option>
  before=$(pgrep -x t-code -U "$(id -u)" | tr '\n' ' ')
  (cd "$HOME" && GDK_BACKEND=x11 GDK_DEBUG=no-portals GTK_USE_PORTAL=0 GTK_A11Y=none \
    exec dbus-run-session --config-file="$work/session.conf" -- "$root/build/t-code" "$1") \
    >> "$work/stderr.log" 2>&1 &
  started=
  for _ in $(seq 100); do
    for p in $(pgrep -x t-code -U "$(id -u)"); do
      [[ " $before" != *" $p "* ]] && grep -qa "XDG_RUNTIME_DIR=$XDG_RUNTIME_DIR" "/proc/$p/environ" 2>/dev/null && started=$p
    done
    [[ -n "$started" ]] && return
    sleep 0.1
  done
}
window_named() { xdotool search --onlyvisible --pid "$1" --name "$2" >/dev/null 2>&1; }
sed -i 's/^reopen-last-project=.*/reopen-last-project=true/' "$XDG_CONFIG_HOME/t-code/settings.ini"
touch "$XDG_RUNTIME_DIR/t-code-$$.sock.plugin" # a plugin's file is no running t-code
start_another --new-window
tcode=$started
project_is_back() { [[ "$(send get-project 2>/dev/null)" == "$project" ]]; }
check "New Window with no window open brings the last project back" eventually project_is_back
start_another --new-window
check "New Window beside an open one asks for a folder" eventually window_named "$started" "Welcome"
[[ -n "$started" ]] && kill -TERM "$started" 2>/dev/null
kill -TERM "$tcode"
eventually gone
start_another --welcome # what Close Project starts
tcode=$started
check "Close Project's window asks for a folder with none open" eventually window_named "$started" "Welcome"
kill -TERM "$started" 2>/dev/null
eventually gone

# Ended by the system (a logout) right after typing: what was typed is saved. Killed without autosave: the
# next start opens the file again, with its bar, though its tab was never in a session.
socket_there() { [[ -S "$XDG_RUNTIME_DIR/t-code-$tcode.sock" ]]; }
end_project="$work/ending"
mkdir -p "$end_project"
echo 'one' > "$end_project/a.txt"
echo 'two' > "$end_project/b.txt"
type_into() { # <file> <text>
  send "open $end_project/$1" > /dev/null
  sleep 0.8
  window=$(xdotool search --onlyvisible --pid "$tcode" | tail -1)
  xdotool windowfocus --sync "$window"
  keys ctrl+End
  xdotool type --delay 5 "$2"
}
sed -i 's/^autosave=.*/autosave=true/' "$XDG_CONFIG_HOME/t-code/settings.ini"
start_another "$end_project"
tcode=$started
eventually socket_there
type_into a.txt "typed last"
kill -TERM "$tcode"
eventually gone
check "a logout right after typing saves the file" file_has "$end_project/a.txt" "typed last"
sed -i 's/^autosave=.*/autosave=false/' "$XDG_CONFIG_HOME/t-code/settings.ini"
start_another "$end_project"
tcode=$started
eventually socket_there
type_into b.txt "never saved"
sleep 2
kill -KILL "$tcode"
eventually gone
session="$XDG_CONFIG_HOME/t-code/session.ini"
check "a crash leaves the open tabs in the session" file_has "$session" "$end_project/b.txt;"
sed -i "s#$end_project/b.txt;##" "$session"
start_another "$end_project"
tcode=$started
has_b() { grep -q '1 more file with unsaved changes' "$log"; }
check "after a crash the file with unsaved changes opens again" eventually has_b
first=$tcode
eventually socket_there

# An open file moved by another program (mv in a terminal) keeps its tab.
mkdir "$end_project/sub"
echo 'three' > "$end_project/c.txt"
send "open $end_project/c.txt" > /dev/null
eventually current_is "$end_project/c.txt"
sleep 0.5
mv "$end_project/c.txt" "$end_project/sub/moved.txt"
check "a file moved with mv keeps its tab" eventually current_is "$end_project/sub/moved.txt"

# A terminal split off beside the first is there again the next time.
window=$(xdotool search --onlyvisible --pid "$tcode" | tail -1)
xdotool windowfocus --sync "$window"
keys ctrl+shift+p
type_text "Split Terminal"
keys Return
split_kept() { grep -q '^terminal-panes=h(' "$session"; }
sleep 1
kill -TERM "$tcode"
eventually gone
check "the session keeps terminals side by side" split_kept
start_another "$end_project"
tcode=$started
eventually socket_there
sleep 1
kill -TERM "$tcode"
eventually gone
check "  ... also after they were opened again" split_kept
start_another "$end_project"
tcode=$started
first=$started
eventually socket_there

# Two windows closing at the same moment (a logout) keep both projects' tabs.
start_another "$project"
tcode=$started
eventually socket_there
send "open $project/notes.md" > /dev/null
tcode=$first
send "open $end_project/a.txt" > /dev/null
sleep 0.5
rm -f "$session"
kill -TERM "$first" "$started"
eventually gone
tcode=$started
eventually gone
check "two windows closing together keep both projects' tabs" \
  test "$(grep -cE '^tabs=.*(notes.md|a.txt);' "$session")" -eq 2
echo "1..$n"
((failed == 0))
