#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#include "builtins.h"
#include "exec.h"
#include "highlight.h"
#include "line.h"
#include "parse.h"
#include "render.h"

#define ESC_WAIT_MS 30
#define INPUT_MAX (16 << 20)

static volatile sig_atomic_t resized;

static void on_winch(int sig) {
	(void)sig;
	resized = 1;
}

static void put(const char *s, size_t n) {
	while (n > 0) {
		ssize_t w = write(STDERR_FILENO, s, n);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			return;
		}
		s += w;
		n -= (size_t)w;
	}
}

static void puts_(const char *s) { put(s, strlen(s)); }

static int term_width(void) {
	struct winsize ws;
	if (ioctl(STDERR_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0)
		return ws.ws_col;
	return 80;
}

static int complete_cb(void *ctx, const char *s, size_t n) {
	(void)ctx;
	struct arena a;
	arena_init(&a);
	struct parse_error pe;
	struct node *nd = parse_program(&a, s, n, &pe);
	arena_free(&a);
	return nd || !pe.incomplete;
}

static int command_cb(void *ctx, const char *name) {
	struct shell *s = ctx;
	if (shell_func(s, name) || builtin_find(name))
		return 1;
	if (strchr(name, '/')) {
		struct stat st;
		return stat(name, &st) == 0 && S_ISREG(st.st_mode) &&
		       access(name, X_OK) == 0;
	}
	char path[PATH_MAX];
	return shell_find_path(s, name, path, sizeof path) == 0;
}

static int glob_cb(void *ctx, const char *word) {
	if (strstr(word, "**"))
		return 1;
	return shell_glob_matches(ctx, word);
}

void line_init(struct line *l) {
	memset(l, 0, sizeof *l);
	edit_init(&l->ed);
}

void line_free(struct line *l) {
	edit_free(&l->ed);
	sl_free(&l->hist);
	ob_free(&l->in);
}

static int enter_raw(struct line *l) {
	if (tcgetattr(STDIN_FILENO, &l->saved) < 0)
		return -1;
	struct termios t = l->saved;
	t.c_iflag &= ~(tcflag_t)(BRKINT | ICRNL | INLCR | IGNCR | ISTRIP | IXON);
	t.c_lflag &= ~(tcflag_t)(ECHO | ICANON | ISIG | IEXTEN);
	t.c_cc[VMIN] = 1;
	t.c_cc[VTIME] = 0;
	if (tcsetattr(STDIN_FILENO, TCSADRAIN, &t) < 0)
		return -1;
	puts_("\x1b[?2004h\x1b[>1u");
	l->shape = -1;
	return 0;
}

static void leave_raw(struct line *l) {
	puts_("\x1b[<u\x1b[?2004l\x1b[0 q");
	tcsetattr(STDIN_FILENO, TCSADRAIN, &l->saved);
}

static void set_shape(struct line *l) {
	int shape = l->ed.mode == EDIT_INSERT ? 5 : 1;
	if (shape == l->shape)
		return;
	l->shape = shape;
	char buf[16];
	snprintf(buf, sizeof buf, "\x1b[%d q", shape);
	puts_(buf);
}

static void draw(struct line *l, struct shell *s, const char *prompt,
                 int final) {
	struct edit *e = &l->ed;
	size_t n = e->buf.n;
	unsigned char *st = xmalloc(n + 1);
	struct hl_env hl = {command_cb, glob_cb, s};
	highlight(e->buf.s, n, &hl, st);
	struct render_in in = {prompt, "  ", e->buf.s,           n,       st,
	                       0,      0,    final ? n : e->cur, l->width};
	if (!final)
		edit_selection(e, &in.sel_a, &in.sel_b);
	struct obuf o = {0};
	struct render_out ro;
	render(&o, &in, l->prev_row, &ro);
	l->prev_row = ro.cur_row;
	put(o.s, o.n);
	ob_free(&o);
	free(st);
}

static void mark_line_start(int width) {
	struct obuf o = {0};
	ob_adds(&o, "\x1b[7m%\x1b[0m");
	for (int i = 1; i < width; i++)
		ob_add(&o, ' ');
	ob_add(&o, '\r');
	put(o.s, o.n);
	ob_free(&o);
}

static int wait_input(int ms) {
	struct pollfd p = {STDIN_FILENO, POLLIN, 0};
	return poll(&p, 1, ms);
}

static int read_more(struct line *l) {
	char buf[4096];
	ssize_t r = read(STDIN_FILENO, buf, sizeof buf);
	if (r < 0)
		return errno == EINTR ? 1 : -1;
	if (r == 0)
		return -1;
	if (l->in.n + (size_t)r > INPUT_MAX)
		l->in.n = 0;
	ob_addn(&l->in, buf, (size_t)r);
	return 1;
}

static void help(struct line *l, struct shell *s, const char *prompt) {
	draw(l, s, prompt, 1);
	puts_("\r\n");
	leave_raw(l);
	struct obuf cmd = {0};
	ob_add(&cmd, '\'');
	for (const char *p = l->ed.help; *p; p++) {
		if (*p == '\'')
			ob_add(&cmd, '\'');
		ob_add(&cmd, *p);
	}
	ob_adds(&cmd, "' --help 2>&1 | less");
	int status = s->status;
	shell_run(s, cmd.s, cmd.n);
	s->status = status;
	ob_free(&cmd);
	enter_raw(l);
	set_shape(l);
	l->prev_row = 0;
	l->width = term_width();
	mark_line_start(l->width);
	draw(l, s, prompt, 0);
}

static void remember(struct line *l) {
	const char *t = l->ed.buf.s;
	if (!l->ed.buf.n)
		return;
	if (l->hist.n && strcmp(l->hist.v[l->hist.n - 1], t) == 0)
		return;
	sl_push(&l->hist, t, l->ed.buf.n);
}

int line_read(struct line *l, struct shell *s, const char *prompt,
              struct obuf *res) {
	struct edit *e = &l->ed;
	edit_reset(e);
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sigemptyset(&sa.sa_mask);
	sa.sa_handler = on_winch;
	sigaction(SIGWINCH, &sa, NULL);
	if (enter_raw(l) < 0)
		return LINE_EOF;
	set_shape(l);
	l->width = term_width();
	l->prev_row = 0;
	mark_line_start(l->width);
	draw(l, s, prompt, 0);
	int result;
	for (;;) {
		struct edit_env env = {complete_cb, s, l->hist.v, l->hist.n};
		struct key k;
		const char *buf = l->in.s ? l->in.s : "";
		size_t used = key_decode(buf, l->in.n, 0, &k);
		if (used == 0 && l->in.n) {
			int r = wait_input(ESC_WAIT_MS);
			if (r == 0) {
				used = key_decode(buf, l->in.n, 1, &k);
			} else if (r > 0) {
				if (read_more(l) < 0) {
					result = LINE_EOF;
					break;
				}
				continue;
			} else {
				continue;
			}
		}
		if (used == 0) {
			if (resized) {
				resized = 0;
				l->width = term_width();
				draw(l, s, prompt, 0);
			}
			if (wait_input(-1) < 0) {
				if (errno == EINTR)
					continue;
				result = LINE_EOF;
				break;
			}
			if (read_more(l) < 0) {
				result = LINE_EOF;
				break;
			}
			continue;
		}
		if (k.code == 'j' && k.mods == MOD_CTRL) {
			k.code = KEY_ENTER;
			k.mods = 0;
		}
		int act = edit_key(e, &k, &env);
		memmove(l->in.s, l->in.s + used, l->in.n - used);
		l->in.n -= used;
		if (act == EDIT_ACCEPT || act == EDIT_CANCEL || act == EDIT_EOF) {
			result = act == EDIT_ACCEPT   ? LINE_OK
			         : act == EDIT_CANCEL ? LINE_CANCEL
			                              : LINE_EOF;
			break;
		}
		if (act == EDIT_HELP) {
			help(l, s, prompt);
			continue;
		}
		set_shape(l);
		if (l->in.n == 0)
			draw(l, s, prompt, 0);
	}
	draw(l, s, prompt, 1);
	if (result == LINE_CANCEL)
		puts_("^C");
	puts_("\r\n");
	leave_raw(l);
	if (result != LINE_EOF)
		remember(l);
	if (result == LINE_OK) {
		res->n = 0;
		ob_addn(res, e->buf.s, e->buf.n);
	}
	return result;
}
