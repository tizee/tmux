/* macOS test interposer: record the injected failure before returning. */
#include <sys/types.h>

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>
#include <util.h>

static pid_t
fail_forkpty(int *master, char *name, struct termios *term, struct winsize *ws)
{
	int fd;

	if (access(getenv("TMUX_TEST_FORK_ARM"), F_OK) == -1)
		return (forkpty(master, name, term, ws));
	fd = open(getenv("TMUX_TEST_FORK_MARKER"), O_WRONLY|O_CREAT|O_EXCL, 0600);
	if (fd == -1)
		_exit(125);
	close(fd);
	errno = EAGAIN;
	return (-1);
}

__attribute__((used, section("__DATA,__interpose")))
static const struct {
	pid_t (*replacement)(int *, char *, struct termios *, struct winsize *);
	pid_t (*original)(int *, char *, struct termios *, struct winsize *);
} interpose = { fail_forkpty, forkpty };
