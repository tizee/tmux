#!/bin/sh
# macOS runtime regression. Run: sh test/test_split_fork_failure.sh ./tmux
set -eu
bin=${1:-./tmux}
tmp=$(mktemp -d /tmp/tmux-fork.XXXXXXXX)
t() { timeout 5 "$bin" -f /dev/null -S "$tmp/socket" "$@"; }
trap 't kill-server >/dev/null 2>&1 || :; rm -rf "$tmp"' EXIT
fail() { echo "FAIL: $*" >&2; exit 1; }

cc -Wall -Wextra -Werror -dynamiclib "$(dirname "$0")/fail-forkpty.c" \
    -o "$tmp/fail.dylib"
# Let setup allocate its PTY, then arm the failure in the isolated server.
timeout 5 env DYLD_INSERT_LIBRARIES="$tmp/fail.dylib" \
    TMUX_TEST_FORK_ARM="$tmp/armed" TMUX_TEST_FORK_MARKER="$tmp/called" LC_ALL=C \
    "$bin" -f /dev/null -S "$tmp/socket" new-session -d -s test 'sleep 60'
snapshot() { t list-panes -t test -F '#{pid} #{pane_id} #{window_layout}'; }
before=$(snapshot)
[ ! -e "$tmp/called" ] || fail 'setup called forkpty'
: > "$tmp/armed"
if msg=$(t split-window -t test 2>&1); then fail 'unexpected split success'; fi
[ -f "$tmp/called" ] || fail 'forkpty failure not injected'
after=$(snapshot) || fail "server unavailable after forkpty failure: $msg"
[ "$after" = "$before" ] || fail "pane or layout changed: $after"
case $msg in
'create pane failed: fork failed: '*) ;;
*) fail "unexpected error: $msg" ;;
esac
echo "PASS: $msg; same server, panes and layout"
