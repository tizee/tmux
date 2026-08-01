#!/bin/sh
# Build and run every standalone unit test in this directory.
#
#   sh test/run.sh            # all suites
#   sh test/run.sh pattern    # only suites whose name matches
#
# The crash-log suites need objects from a normal `make`; they are skipped
# with a notice when those objects are absent.

set -u

cd "$(dirname "$0")/.." || exit 1

CC=${CC:-cc}
OUT=${TMPDIR:-/tmp}/tmux-tests
FILTER=${1:-}

# Header/lib search paths for libevent (needed by tmux.h in some suites).
EVENT_INC=""
EVENT_LIB=""
for d in /opt/homebrew/opt/libevent /usr/local/opt/libevent /usr; do
	if [ -f "$d/include/event2/event.h" ]; then
		EVENT_INC="-I$d/include"
		EVENT_LIB="-L$d/lib"
		break
	fi
done

# Test harnesses define non-static stubs on purpose, so -Wmissing-prototypes
# is not useful here.
WARN="-Wall -Wextra -Wshadow -Wstrict-prototypes"
COMPAT="-DHAVE_STRLCPY=1 -DHAVE_STRLCAT=1 -DHAVE_CLOCK_GETTIME=1 -DHAVE_FLOCK=1"

mkdir -p "$OUT"
fail=0
ran=0
skipped=0

run_suite() {
	name=$1
	shift
	case "$name" in
	*"$FILTER"*) ;;
	*) return 0 ;;
	esac

	printf '=== %s ===\n' "$name"
	if ! $CC $WARN -o "$OUT/$name" "$@" 2>"$OUT/$name.buildlog"; then
		echo "BUILD FAILED"
		cat "$OUT/$name.buildlog"
		fail=$((fail + 1))
		return 1
	fi
	if [ -s "$OUT/$name.buildlog" ]; then
		echo "--- build warnings ---"
		cat "$OUT/$name.buildlog"
	fi
	ran=$((ran + 1))
	if ! "$OUT/$name"; then
		fail=$((fail + 1))
	fi
	echo
}

need_objects() {
	for o in "$@"; do
		[ -f "$o" ] || return 1
	done
	return 0
}

run_suite test_pattern test/test_pattern.c capture-pattern.c
run_suite test_hint test/test_hint.c capture-hint.c
run_suite test_version test/test_version.c version-format.c
run_suite test_crash_ring $COMPAT -I. $EVENT_INC test/test_crash_ring.c crash-log.c

CRASH_LOG_OBJS="crash-log.o log.o xmalloc.o compat/vis.o \
	compat/reallocarray.o compat/recallocarray.o compat/explicit_bzero.o"

if need_objects $CRASH_LOG_OBJS; then
	run_suite test_crash_log $EVENT_INC test/test_crash_log.c \
		$CRASH_LOG_OBJS $EVENT_LIB -levent_core
else
	echo "=== test_crash_log ==="
	echo "SKIPPED: needs objects from a normal \`make\` (crash-log.o log.o ...)"
	echo
	skipped=$((skipped + 1))
fi

echo "-------------------------------------------"
if [ "$fail" -eq 0 ]; then
	echo "ALL SUITES PASSED ($ran ran, $skipped skipped)"
else
	echo "$fail SUITE(S) FAILED ($ran ran, $skipped skipped)"
fi
exit "$fail"
