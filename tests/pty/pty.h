#ifndef HERMIT_PTY_H
#define HERMIT_PTY_H

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

struct term {
	int fd;
	pid_t pid;
	char buf[1 << 17];
	size_t n, pos;
	int esc;
	char raw[1 << 17];
	size_t nraw;
};

static char pty_home_dir[256];

static inline void pty_home_clean(void) {
	char cmd[300];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", pty_home_dir);
	if (system(cmd) != 0)
		perror("rm error");
}

static inline const char *pty_home(void) {
	if (!pty_home_dir[0]) {
		snprintf(pty_home_dir, sizeof pty_home_dir, "%s/hermit-pty.XXXXXX",
		         getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
		if (!mkdtemp(pty_home_dir)) {
			perror("mkdtemp error");
			exit(1);
		}
		atexit(pty_home_clean);
	}
	return pty_home_dir;
}

static inline long now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static inline void pause_ms(int ms) {
	struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
	nanosleep(&ts, NULL);
}

static inline int term_open(struct term *t) {
	memset(t, 0, sizeof *t);
	int m = posix_openpt(O_RDWR | O_NOCTTY);
	if (m < 0 || grantpt(m) < 0 || unlockpt(m) < 0)
		return -1;
	const char *home = pty_home();
	struct winsize ws = {24, 80, 0, 0};
	ioctl(m, TIOCSWINSZ, &ws);
	char *name = ptsname(m);
	pid_t pid = fork();
	if (pid < 0)
		return -1;
	if (pid == 0) {
		setsid();
		int sl = open(name, O_RDWR);
		if (sl < 0)
			_exit(127);
		dup2(sl, 0);
		dup2(sl, 1);
		dup2(sl, 2);
		if (sl > 2)
			close(sl);
		close(m);
		setenv("LANG", "C", 1);
		setenv("LC_ALL", "C", 1);
		setenv("TERM", "xterm-256color", 1);
		setenv("HOME", home, 1);
		execl("./hermit", "hermit", (char *)NULL);
		_exit(127);
	}
	t->fd = m;
	t->pid = pid;
	return 0;
}

static inline void term_read(struct term *t, int ms) {
	long end = now_ms() + ms;
	for (;;) {
		long left = end - now_ms();
		if (left <= 0)
			return;
		struct pollfd p = {t->fd, POLLIN, 0};
		if (poll(&p, 1, (int)left) <= 0)
			return;
		char tmp[4096];
		ssize_t r = read(t->fd, tmp, sizeof tmp);
		if (r <= 0)
			return;
		for (ssize_t i = 0; i < r && t->nraw + 1 < sizeof t->raw; i++)
			t->raw[t->nraw++] = tmp[i];
		t->raw[t->nraw] = '\0';
		for (ssize_t i = 0; i < r && t->n + 1 < sizeof t->buf; i++) {
			char c = tmp[i];
			if (t->esc == 1) {
				t->esc = c == '[' ? 2 : c == ']' ? 3 : 0;
			} else if (t->esc == 2) {
				if (c >= 0x40 && c <= 0x7e)
					t->esc = 0;
			} else if (t->esc == 3) {
				if (c == '\a' || c == '\\')
					t->esc = 0;
			} else if (c == 0x1b) {
				t->esc = 1;
			} else if (c != '\r') {
				t->buf[t->n++] = c;
			}
		}
		t->buf[t->n] = '\0';
		return;
	}
}

static inline const char *expect(struct term *t, const char *want, int ms) {
	long end = now_ms() + ms;
	for (;;) {
		char *hit = strstr(t->buf + t->pos, want);
		if (hit) {
			t->pos = (size_t)(hit - t->buf) + strlen(want);
			return hit + strlen(want);
		}
		long left = end - now_ms();
		if (left <= 0)
			return NULL;
		term_read(t, (int)left);
	}
}

static inline void dump_tail(struct term *t, int ws) {
	size_t from = t->n > 1200 ? t->n - 1200 : 0;
	printf("# wait status %d, last of the screen:\n# ", ws);
	for (size_t i = from; i < t->n; i++) {
		char c = t->buf[i];
		if (c == '\n')
			printf("\n# ");
		else if ((unsigned char)c >= 0x20)
			putchar(c);
	}
	putchar('\n');
}

static inline void ready(struct term *t) {
	expect(t, "> ", 5000);
	pause_ms(100);
}

static inline void send(struct term *t, const char *s) {
	ssize_t w = write(t->fd, s, strlen(s));
	(void)w;
}

static inline long expect_num(struct term *t, const char *before) {
	const char *p = expect(t, before, 5000);
	if (!p)
		return -1;
	while (!strchr(p, '\n')) {
		term_read(t, 200);
		p = t->buf + t->pos;
	}
	return strtol(p, NULL, 10);
}

static inline int term_close(struct term *t) {
	close(t->fd);
	int ws = 0;
	if (t->pid < 0)
		return 0;
	for (int i = 0; i < 100; i++) {
		if (waitpid(t->pid, &ws, WNOHANG) == t->pid)
			return ws;
		pause_ms(50);
	}
	kill(t->pid, SIGKILL);
	waitpid(t->pid, &ws, 0);
	return -1;
}

static inline int term_wait(struct term *t) {
	int ws;
	long end = now_ms() + 5000;
	while (now_ms() < end) {
		term_read(t, 50);
		if (waitpid(t->pid, &ws, WNOHANG) == t->pid) {
			t->pid = -1;
			return ws;
		}
		pause_ms(10);
	}
	return -1;
}

#endif
