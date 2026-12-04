/* Bench-only hooks for st's PTY read and present path. One outstanding key.
 * Ignore the initial blue marker, then look for alternating red/blue echoes.
 * Retain partial matches across reads; background traffic has no such SGR. */
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <X11/Xlib.h>

ssize_t __real_read(int, void *, size_t);
int __real_XFlush(Display *);
static int sink = -1, pending, blue;
static size_t matched;

__attribute__((constructor)) static void
init(void)
{
	const char *s = getenv("ST_BENCH_FLUSH_FD");
	if (s) {
		sink = atoi(s);
		if (fcntl(sink, F_SETFD, FD_CLOEXEC) < 0) abort();
		unsetenv("ST_BENCH_FLUSH_FD");
	}
}

ssize_t
__wrap_read(int fd, void *buf, size_t len)
{
	ssize_t n = __real_read(fd, buf, len);
	if (sink < 0 || pending) return n;
	const char *marker = blue ? "\033[48;2;16;32;240m " : "\033[48;2;240;16;32m ";
	for (ssize_t i = 0; i < n; ++i) {
		char c = ((char *)buf)[i];
		matched = c == marker[matched] ? matched+1 : c == marker[0];
		if (!marker[matched]) {
			matched = 0;
			pending = 1;
			break;
		}
	}
	return n;
}

int
__wrap_XFlush(Display *dpy)
{
	int r = __real_XFlush(dpy);
	if (pending) {
		struct timespec t;
		clock_gettime(CLOCK_MONOTONIC, &t);
		uint64_t ns = (uint64_t)t.tv_sec*1000000000 + t.tv_nsec;
		if (write(sink, &ns, sizeof(ns)) != sizeof(ns)) abort();
		pending = 0;
		blue = !blue;
	}
	return r;
}
