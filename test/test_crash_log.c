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

/*
 * Tests the fatal()/fatalx() dump path of the crash logger: those die by
 * exit(1) without a signal, so the file must be written before the exit.
 * fatalx() cannot return, so each case runs in a forked child.
 *
 * Build (needs objects from a normal `make`):
 *   cc -Wall -o /tmp/test_crash_log test/test_crash_log.c crash-log.o log.o \
 *      xmalloc.o compat/vis.o -levent_core -L<libevent lib dir>
 */

#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Declared here rather than via tmux.h so the test stays standalone. */
void	crash_log_init(const char *);
void	log_debug(const char *, ...);
void	fatalx(const char *, ...) __attribute__((__noreturn__));

#define TESTDIR "/tmp/tmux-crash-log-test"

static int	failures;

static void
check(int cond, const char *what)
{
	if (cond)
		printf("ok   - %s\n", what);
	else {
		printf("FAIL - %s\n", what);
		failures++;
	}
}

/* Read the crash file written by the child; NULL if it is missing. */
static char *
read_crash_file(pid_t pid)
{
	char		 path[256];
	static char	 buf[256 * 1024];
	FILE		*f;
	size_t		 n;

	snprintf(path, sizeof path, "%s/tmux-crash-%ld.log", TESTDIR,
	    (long)pid);
	if ((f = fopen(path, "r")) == NULL)
		return (NULL);
	n = fread(buf, 1, sizeof buf - 1, f);
	buf[n] = '\0';
	fclose(f);
	return (buf);
}

/*
 * Fork a child that logs some lines and then dies via fatalx(); return its pid
 * so the parent can read the file it left behind.
 */
static pid_t
run_fatal_child(int noisy)
{
	pid_t	pid;
	int	status, i;

	/* Flush first: the child would otherwise re-emit our stdout buffer. */
	fflush(stdout);
	if ((pid = fork()) == 0) {
		crash_log_init(TESTDIR);
		log_debug("cmd: a marker line");
		if (noisy) {
			for (i = 0; i < 10; i++)
				log_debug("utf8_to_data: noise %d", i);
		}
		fatalx("invalid UTF-8 width: %u", 7);
		/* NOTREACHED */
	}
	waitpid(pid, &status, 0);
	check(WIFEXITED(status) && WEXITSTATUS(status) == 1,
	    noisy ? "noisy child exited 1 (no signal)"
		  : "child exited 1 (no signal)");
	return (pid);
}

/*
 * The signal handler and fatal() share crash_dump(); make sure the signal side
 * still writes its own header and re-raises so the OS crash reporter runs.
 */
static void
test_signal_path_still_works(void)
{
	pid_t	 pid;
	int	 status;
	char	*out;

	unsetenv("TMUX_CRASH_LOG_NOISE");
	fflush(stdout);
	if ((pid = fork()) == 0) {
		crash_log_init(TESTDIR);
		log_debug("cmd: a marker line");
		raise(SIGSEGV);
		_exit(0);
	}
	waitpid(pid, &status, 0);
	check(WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV,
	    "signal is re-raised after the dump");

	out = read_crash_file(pid);
	check(out != NULL, "signal handler wrote a crash file");
	if (out == NULL)
		return;
	check(strstr(out, "signal: SIGSEGV (11)") != NULL,
	    "header names the signal");
	check(strstr(out, "exit: fatal") == NULL,
	    "header does not claim a fatal exit");
	check(strstr(out, "cmd: a marker line") != NULL,
	    "ring trail present");
	check(strstr(out, "=== end ===") != NULL, "file is complete");
}

static void
test_fatal_writes_file(void)
{
	char	*out;

	unsetenv("TMUX_CRASH_LOG_NOISE");
	out = read_crash_file(run_fatal_child(0));

	check(out != NULL, "fatalx() wrote a crash file");
	if (out == NULL)
		return;
	check(strstr(out, "exit: fatal (no signal)") != NULL,
	    "header records a fatal exit, not a signal");
	check(strstr(out, "reason: fatal: invalid UTF-8 width: 7") != NULL,
	    "header repeats the fatalx() message");
	check(strstr(out, "--- backtrace ---") != NULL, "backtrace present");
	check(strstr(out, "cmd: a marker line") != NULL,
	    "ring trail present");
	check(strstr(out, "=== end ===") != NULL, "file is complete");
}

static void
test_noise_dropped_by_default(void)
{
	char	*out;

	unsetenv("TMUX_CRASH_LOG_NOISE");
	out = read_crash_file(run_fatal_child(1));

	check(out != NULL, "crash file written with noise present");
	if (out == NULL)
		return;
	check(strstr(out, "utf8_to_data: noise 3") == NULL,
	    "render noise is dropped from the ring by default");
	check(strstr(out, "(ring: dropped 10 render-noise lines)") != NULL,
	    "dropped noise is summarised");
	check(strstr(out, "ring: render-noise filter off") == NULL,
	    "header does not claim the filter is off");
}

static void
test_noise_kept_with_env(void)
{
	char	*out;

	setenv("TMUX_CRASH_LOG_NOISE", "keep", 1);
	out = read_crash_file(run_fatal_child(1));
	unsetenv("TMUX_CRASH_LOG_NOISE");

	check(out != NULL, "crash file written with noise kept");
	if (out == NULL)
		return;
	check(strstr(out, "utf8_to_data: noise 3") != NULL,
	    "TMUX_CRASH_LOG_NOISE=keep retains render lines");
	check(strstr(out, "(ring: dropped") == NULL,
	    "nothing is counted as dropped when the filter is off");
	check(strstr(out, "ring: render-noise filter off") != NULL,
	    "header flags that the filter was off");
}

/*
 * The crash file is opened with O_CREAT|O_TRUNC in a directory that may be
 * shared. A symlink planted at the crash path must not be followed, or a
 * crash would truncate whatever it points at.
 */
static void
test_symlink_at_crash_path_not_followed(void)
{
	pid_t	 pid;
	int	 status;
	char	 target[256], link[256], buf[64];
	FILE	*f;

	snprintf(target, sizeof target, "%s/precious", TESTDIR);
	if ((f = fopen(target, "w")) == NULL) {
		check(0, "could not create symlink target");
		return;
	}
	fputs("do not truncate me", f);
	fclose(f);

	fflush(stdout);
	if ((pid = fork()) == 0) {
		/* The child knows the path crash_log_init() will pick. */
		snprintf(link, sizeof link, "%s/tmux-crash-%ld.log", TESTDIR,
		    (long)getpid());
		unlink(link);
		if (symlink(target, link) != 0)
			_exit(2);
		crash_log_init(TESTDIR);
		log_debug("cmd: a marker line");
		fatalx("boom");
		/* NOTREACHED */
	}
	waitpid(pid, &status, 0);
	check(WIFEXITED(status) && WEXITSTATUS(status) == 1,
	    "symlink child exited 1");

	if ((f = fopen(target, "r")) == NULL) {
		check(0, "symlink target should still exist");
		return;
	}
	buf[0] = '\0';
	if (fgets(buf, sizeof buf, f) == NULL)
		buf[0] = '\0';
	fclose(f);
	check(strcmp(buf, "do not truncate me") == 0,
	    "symlink target must not be truncated by the crash dump");

	snprintf(link, sizeof link, "%s/tmux-crash-%ld.log", TESTDIR,
	    (long)pid);
	unlink(link);
	unlink(target);
}

int
main(void)
{
	mkdir(TESTDIR, 0700);

	test_fatal_writes_file();
	test_signal_path_still_works();
	test_noise_dropped_by_default();
	test_noise_kept_with_env();
	test_symlink_at_crash_path_not_followed();

	if (failures != 0) {
		printf("\n%d test(s) failed\n", failures);
		return (1);
	}
	printf("\nall tests passed\n");
	return (0);
}
