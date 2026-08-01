/* $OpenBSD$ */

/*
 * Copyright (c) 2025 tizee <tizee@github.com>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF MIND, USE, DATA OR PROFITS, WHETHER
 * IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING
 * OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include <sys/types.h>
#include <sys/stat.h>

#include <dirent.h>
#include <execinfo.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tmux.h"
#include "crash-log.h"

#define CRASH_ALT_STACK	 (128 * 1024)
#define CRASH_KEEP_FILES 20
#define CRASH_PATH_MAX	 4096

/* Prefix of every crash file name, and how many one prune pass can consider. */
#define CRASH_FILE_PREFIX	"tmux-crash-"
#define CRASH_PRUNE_WINDOW	256

/*
 * The ring is written by the (single-threaded) server whenever it logs, and
 * read from the signal handler. A signal can interrupt a half-written slot;
 * that is acceptable — the ring is a best-effort trail, not a transaction log.
 */
static char			crash_ring[CRASH_RING_LINES][CRASH_RING_LINE];
static volatile unsigned	crash_ring_head;
static volatile unsigned	crash_ring_dropped;

static char			crash_path[CRASH_PATH_MAX];  /* built at init */
static char			crash_altstack[CRASH_ALT_STACK];
static volatile sig_atomic_t	crash_in_handler;

/*
 * Per-glyph render lines fire five-plus times per drawn character; a busy TUI
 * pane floods the ring with them and evicts the command-level events that
 * actually explain a crash. Drop them at the ring (they are victim residue,
 * not leads — see docs/DEBUGGING.md §1.1) and fold each run into a single
 * summary line so the timeline still shows a render burst happened.
 *
 * The exception is a crash *inside* the render path (the utf8.c/tty.c width
 * and bounds assertions): there the dropped lines are the lead, not residue.
 * Set TMUX_CRASH_LOG_NOISE=keep before starting the server to retain them.
 */
static const char *crash_noise[] = {
	"utf8_to_data:",
	"utf8_from_data:",
	"UTF-8 ",
	"utf8proc_wcwidth(",
	"input_top_bit_set",
	"screen_write_combine:",
};
static size_t	crash_noise_len[nitems(crash_noise)];

/*
 * Both -1 until the first record or crash_log_init() resolves them; then 0
 * or 1. Resolution reads the environment, which is not async-signal-safe, so
 * it happens only on the record path and at init -- never in the handler,
 * which reads the already-resolved values.
 */
static int			crash_log_enabled = -1;
static int			crash_noise_keep = -1;

static void
crash_log_resolve(void)
{
	const char	*e;
	unsigned	 i;

	if (crash_log_enabled != -1)
		return;

	e = getenv("TMUX_CRASH_LOG");
	crash_log_enabled = (e == NULL || strcmp(e, "off") != 0);

	e = getenv("TMUX_CRASH_LOG_NOISE");
	crash_noise_keep = (e != NULL && strcmp(e, "keep") == 0);

	for (i = 0; i < nitems(crash_noise); i++)
		crash_noise_len[i] = strlen(crash_noise[i]);
}

/*
 * Whether lines are being recorded. Callers check this before formatting a
 * line: recording runs on every log call even when file logging is off, so
 * the format cost is the whole cost when the ring is switched off.
 */
int
crash_log_recording(void)
{
	crash_log_resolve();
	return (crash_log_enabled);
}

static int
crash_noise_dropped(void)
{
	return (!crash_noise_keep);
}

static void
crash_ring_put(const char *line)
{
	unsigned	slot = crash_ring_head % CRASH_RING_LINES;

	strlcpy(crash_ring[slot], line, CRASH_RING_LINE);
	crash_ring_head++;
}

void
crash_log_record(const char *line)
{
	unsigned	i;
	char		summary[64];

	if (!crash_log_recording())
		return;

	if (crash_noise_dropped()) {
		for (i = 0; i < nitems(crash_noise); i++) {
			if (strncmp(line, crash_noise[i],
			    crash_noise_len[i]) == 0) {
				crash_ring_dropped++;
				return;
			}
		}
	}
	if (crash_ring_dropped > 0) {
		(void)snprintf(summary, sizeof summary,
		    "(ring: dropped %u render-noise lines)",
		    (unsigned)crash_ring_dropped);
		crash_ring_dropped = 0;
		crash_ring_put(summary);
	}
	crash_ring_put(line);
}

/* Read-only ring accessors, for tests and future introspection. */
unsigned
crash_log_ring_head(void)
{
	return (crash_ring_head);
}

const char *
crash_log_ring_line(unsigned idx)
{
	return (crash_ring[idx % CRASH_RING_LINES]);
}

/* Async-signal-safe unsigned -> decimal. Returns the written length. */
static size_t
crash_utoa(unsigned long v, char *buf, size_t len)
{
	char	tmp[24];
	size_t	i = 0, j = 0;

	if (len == 0)
		return (0);
	do {
		tmp[i++] = '0' + (char)(v % 10);
		v /= 10;
	} while (v != 0 && i < sizeof tmp);
	while (i > 0 && j < len - 1)
		buf[j++] = tmp[--i];
	buf[j] = '\0';
	return (j);
}

/* Async-signal-safe: write a NUL-terminated string. */
static void
crash_puts(int fd, const char *s)
{
	size_t	len = 0;

	while (s[len] != '\0')
		len++;
	(void)write(fd, s, len);
}

/* Async-signal-safe: no strsignal (not signal-safe). */
static const char *
crash_signame(int sig)
{
	switch (sig) {
	case SIGSEGV:
		return ("SIGSEGV");
	case SIGBUS:
		return ("SIGBUS");
	case SIGABRT:
		return ("SIGABRT");
	case SIGILL:
		return ("SIGILL");
	case SIGFPE:
		return ("SIGFPE");
	default:
		return ("signal");
	}
}

/*
 * Write the crash file. sig is the fatal signal, or 0 when called from
 * fatal()/fatalx(), which die by exit(1) without ever raising a signal.
 * Shared with the signal handler, so it uses only async-signal-safe calls.
 */
static void
crash_dump(int sig)
{
	void		*bt[64];
	int		 fd, n;
	unsigned	 head, start, i;
	char		 num[24];

	if (crash_path[0] == '\0')
		return;		/* not armed: client process, or pre-init */

	/*
	 * O_NOFOLLOW: the socket directory can be shared, and a symlink left
	 * at the crash path would otherwise be followed and truncated.
	 */
	fd = open(crash_path, O_CREAT | O_WRONLY | O_TRUNC | O_NOFOLLOW, 0600);
	if (fd == -1)
		return;

	crash_puts(fd, "=== tmux crash ===\n");
	if (sig != 0) {
		crash_puts(fd, "signal: ");
		crash_puts(fd, crash_signame(sig));
		crash_puts(fd, " (");
		crash_utoa((unsigned long)sig, num, sizeof num);
		crash_puts(fd, num);
		crash_puts(fd, ")\n");
	} else {
		/*
		 * log_vwrite() recorded the fatal line into the ring just
		 * before we were called, so the newest slot is the reason;
		 * repeat it here instead of making the reader hunt for the
		 * end of the trail.
		 */
		crash_puts(fd, "exit: fatal (no signal)\nreason: ");
		if (crash_ring_head > 0) {
			crash_puts(fd, crash_ring[(crash_ring_head - 1) %
			    CRASH_RING_LINES]);
		}
		crash_puts(fd, "\n");
	}
	crash_puts(fd, "pid: ");
	crash_utoa((unsigned long)getpid(), num, sizeof num);
	crash_puts(fd, num);
	if (!crash_noise_dropped())
		crash_puts(fd, "\nring: render-noise filter off");

	crash_puts(fd, "\n--- backtrace ---\n");
	n = backtrace(bt, 64);
	backtrace_symbols_fd(bt, n, fd);

	crash_puts(fd, "--- recent log ring (oldest first) ---\n");
	head = crash_ring_head;
	start = (head > CRASH_RING_LINES) ? head - CRASH_RING_LINES : 0;
	for (i = start; i < head; i++) {
		const char	*l = crash_ring[i % CRASH_RING_LINES];

		if (l[0] != '\0') {
			crash_puts(fd, l);
			(void)write(fd, "\n", 1);
		}
	}
	if (crash_ring_dropped > 0) {
		/* Noise dropped after the last kept line: flush the pending
		 * count signal-safely so the trail's end is not silently
		 * missing a render burst. */
		crash_puts(fd, "(ring: dropped ");
		crash_utoa((unsigned long)crash_ring_dropped, num, sizeof num);
		crash_puts(fd, num);
		crash_puts(fd, " render-noise lines)\n");
	}
	crash_puts(fd, "=== end ===\n");
	(void)close(fd);
}

/*
 * Dump from the fatal()/fatalx() path. Those die by exit(1), so without this
 * neither the crash file nor the OS crash reporter records anything -- and the
 * render-path assertions in utf8.c and tty.c all die that way.
 */
void
crash_log_dump(void)
{
	if (crash_in_handler)
		return;		/* a signal dump is already on file */
	crash_in_handler = 1;
	crash_dump(0);
}

static void
crash_handler(int sig)
{
	/* If we fault again while handling, do not loop. */
	if (crash_in_handler)
		_exit(128 + sig);
	crash_in_handler = 1;

	crash_dump(sig);

	/*
	 * Re-raise so the OS crash reporter runs too. SA_RESETHAND has already
	 * restored the default disposition, and the signal is blocked until we
	 * return, so this delivers the default action on the way out.
	 */
	raise(sig);
}

/*
 * Keep only the newest CRASH_KEEP_FILES crash files. Runs at init time on the
 * normal path, so ordinary libc calls are fine here (unlike the handler).
 * One pass considers at most CRASH_PRUNE_WINDOW files; a directory holding
 * more than that converges over successive server starts.
 */
static void
crash_prune(const char *dir)
{
	DIR		*d;
	struct dirent	*de;
	struct stat	 st;
	struct {
		char	name[256];
		time_t	mtime;
	}		 ents[CRASH_PRUNE_WINDOW];
	unsigned	 n = 0, i, j, oldest;
	int		 truncated = 0;
	char		 path[CRASH_PATH_MAX];

	d = opendir(dir);
	if (d == NULL)
		return;
	while ((de = readdir(d)) != NULL) {
		if (strncmp(de->d_name, CRASH_FILE_PREFIX,
		    sizeof CRASH_FILE_PREFIX - 1) != 0)
			continue;
		if (n == nitems(ents)) {
			truncated = 1;
			break;
		}
		xsnprintf(path, sizeof path, "%s/%s", dir, de->d_name);
		if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode))
			continue;	/* skip symlinks and directories */
		strlcpy(ents[n].name, de->d_name, sizeof ents[n].name);
		ents[n].mtime = st.st_mtime;
		n++;
	}
	closedir(d);

	while (n > CRASH_KEEP_FILES) {
		oldest = 0;
		for (i = 1; i < n; i++) {
			if (ents[i].mtime < ents[oldest].mtime)
				oldest = i;
		}
		xsnprintf(path, sizeof path, "%s/%s", dir, ents[oldest].name);
		(void)unlink(path);
		for (j = oldest; j + 1 < n; j++)
			ents[j] = ents[j + 1];
		n--;
	}

	if (truncated) {
		log_debug("crash log: more than %u files in %s, pruning the "
		    "rest on a later start", (unsigned)nitems(ents), dir);
	}
}

void
crash_log_init(const char *dir)
{
	static const int	sigs[] = {
		SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGFPE
	};
	struct sigaction	sa;
	stack_t			ss;
	char			num[24];
	void			*warm[1];
	unsigned		i;

	if (dir == NULL || *dir == '\0')
		dir = "/tmp";
	(void)mkdir(dir, 0700);

	/*
	 * Resolve the environment now, on the normal path: the handler must
	 * never call getenv(), which is not async-signal-safe.
	 */
	crash_log_resolve();

	/* Precompute the crash file path: <dir>/tmux-crash-<pid>.log */
	strlcpy(crash_path, dir, sizeof crash_path);
	strlcat(crash_path, "/" CRASH_FILE_PREFIX, sizeof crash_path);
	crash_utoa((unsigned long)getpid(), num, sizeof num);
	strlcat(crash_path, num, sizeof crash_path);
	strlcat(crash_path, ".log", sizeof crash_path);

	crash_prune(dir);

	/*
	 * Take one backtrace now. The first call can fault in the unwinder,
	 * which may allocate -- doing that for the first time inside the
	 * handler is exactly where it must not happen.
	 */
	(void)backtrace(warm, nitems(warm));

	/* Alternate stack so a stack-overflow SIGSEGV can still be handled. */
	ss.ss_sp = crash_altstack;
	ss.ss_size = sizeof crash_altstack;
	ss.ss_flags = 0;
	(void)sigaltstack(&ss, NULL);

	memset(&sa, 0, sizeof sa);
	sa.sa_handler = crash_handler;
	sa.sa_flags = SA_ONSTACK | SA_RESETHAND;
	sigemptyset(&sa.sa_mask);
	for (i = 0; i < nitems(sigs); i++)
		(void)sigaction(sigs[i], &sa, NULL);

	log_debug("crash log armed: %s", crash_path);
}
