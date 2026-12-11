#include <errno.h>
#include <fcntl.h>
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
#define CMDFILE_MAX (64 << 10)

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

static void term_size(struct line *l) {
	struct winsize ws;
	l->width = 80;
	l->rows = 24;
	if (ioctl(STDERR_FILENO, TIOCGWINSZ, &ws) == 0) {
		if (ws.ws_col > 0)
			l->width = ws.ws_col;
		if (ws.ws_row > 0)
			l->rows = ws.ws_row;
	}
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
	if (shell_func(s, name) || builtin_find(name) || shell_abbr_find(s, name))
		return 1;
	struct obuf fn = {0};
	int has_fn = *name && shell_fn_file(s, name, &fn) == 0;
	ob_free(&fn);
	if (has_fn)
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

void line_init(struct line *l, const char *home) {
	const char *term = getenv("TERM");
	memset(l, 0, sizeof *l);
	edit_init(&l->ed);
	history_init(&l->file, home);
	l->layers = term && !strcmp(term, "frost");
}

void line_free(struct line *l) {
	if (l->cmdfile)
		unlink(l->cmdfile);
	free(l->cmdfile);
	edit_free(&l->ed);
	history_free(&l->file);
	sources_free(&l->src);
	sl_free(&l->hist);
	ob_free(&l->in);
}

void line_cmdfile(struct line *l, struct shell *s) {
	const char *dir = getenv("XDG_RUNTIME_DIR");
	struct stat st;
	if (!dir || dir[0] != '/' || stat(dir, &st) < 0 || !S_ISDIR(st.st_mode) ||
	    st.st_uid != geteuid() || (st.st_mode & 077))
		return;
	struct obuf p = {0};
	char pid[24];
	snprintf(pid, sizeof pid, "%ld", (long)getpid());
	ob_adds(&p, dir);
	ob_adds(&p, "/hermit-line.");
	ob_adds(&p, pid);
	unlink(p.s);
	l->cmdfile = p.s;
	shell_export(s, "HERMIT_LINE", p.s);
}

static int take_cmdfile(struct line *l, struct obuf *out) {
	out->n = 0;
	if (!l->cmdfile)
		return -1;
	int fd = open(l->cmdfile, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	unlink(l->cmdfile);
	if (fd < 0)
		return -1;
	struct stat st;
	int rc = -1;
	if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == geteuid() &&
	    st.st_size <= CMDFILE_MAX) {
		char buf[4096];
		ssize_t r;
		rc = 0;
		while ((r = read(fd, buf, sizeof buf)) > 0 && out->n < CMDFILE_MAX)
			for (ssize_t i = 0; i < r; i++)
				if ((unsigned char)buf[i] >= 0x20 || buf[i] == '\n' ||
				    buf[i] == '\t')
					ob_add(out, buf[i]);
		if (r < 0)
			rc = -1;
	}
	close(fd);
	while (out->n && (out->s[out->n - 1] == '\n' || out->s[out->n - 1] == ' '))
		out->n--;
	return rc;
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

static size_t cand_cb(void *ctx, const char *s, size_t cur, struct cands *out,
                      size_t *start) {
	struct line *l = ctx;
	struct comp_env env;
	sources_env(&l->src, &env);
	return complete(s, cur, &env, out, start);
}

static const char *abbr_cb(void *ctx, const char *word) {
	return shell_abbr_find(ctx, word);
}

static struct edit_env env_of(struct line *l, struct shell *s) {
	struct edit_env env = {.complete = complete_cb,
	                       .ctx = s,
	                       .hist = l->hist.v,
	                       .nhist = l->hist.n,
	                       .all = l->file.all.v,
	                       .nall = l->file.all.n,
	                       .candidates = cand_cb,
	                       .cctx = l,
	                       .abbr = abbr_cb,
	                       .actx = s};
	return env;
}

static size_t shared_dir(const struct edit *e) {
	const char *w = e->buf.s ? e->buf.s + e->wstart : "";
	size_t dir = 0;
	for (size_t i = e->wstart; i < e->cur; i++)
		if (e->buf.s[i] == '/')
			dir = i - e->wstart + 1;
	for (size_t i = 0; dir && i < e->cands.n; i++)
		if (strncmp(e->cands.v[i].text, w, dir) || !e->cands.v[i].text[dir])
			dir = 0;
	return dir;
}

static void draw(struct line *l, struct shell *s, const char *prompt,
                 int final) {
	struct edit *e = &l->ed;
	struct edit_env env = env_of(l, s);
	struct render_in in;
	char **rows = NULL;
	size_t nrows = 0;
	memset(&in, 0, sizeof in);
	in.cont = "  ";
	in.width = l->width;
	in.layers = l->layers;
	unsigned char *st = NULL;
	if (e->searching && !final) {
		in.prompt = "search: ";
		in.text = e->query.s ? e->query.s : "";
		in.len = e->query.n;
		in.cur = in.len;
		size_t room = l->rows > 6 ? (size_t)l->rows - 5 : 1;
		if (room > 10)
			room = 10;
		size_t first = e->sel >= room ? e->sel - room + 1 : 0;
		in.menu = e->matches + first;
		in.nmenu = e->nmatch - first < room ? e->nmatch - first : room;
		in.menu_sel = e->sel - first;
		in.menu_first = first;
		in.menu_total = e->nmatch;
	} else {
		size_t n = e->buf.n;
		st = xmalloc(n + 1);
		struct hl_env hl = {command_cb, glob_cb, s};
		highlight(e->buf.s, n, &hl, st);
		in.prompt = prompt;
		in.text = e->buf.s;
		in.len = n;
		in.st = st;
		in.cur = final ? n : e->cur;
		if (!final) {
			edit_selection(e, &in.sel_a, &in.sel_b);
			in.hint = edit_hint(e, &env);
		}
		if (!final && e->menu && e->cands.n) {
			size_t room = l->rows > 6 ? (size_t)l->rows - 5 : 1;
			if (room > 10)
				room = 10;
			size_t first = e->msel >= room ? e->msel - room + 1 : 0;
			size_t count =
			    e->cands.n - first < room ? e->cands.n - first : room;
			size_t dir = shared_dir(e);
			rows = xmalloc((count + 1) * sizeof *rows);
			for (size_t i = 0; i < count; i++) {
				struct cand *c = &e->cands.v[first + i];
				struct obuf r = {0};
				ob_adds(&r, c->text + dir);
				if (c->desc) {
					ob_add(&r, '\t');
					ob_adds(&r, c->desc);
				}
				rows[i] = r.s;
			}
			nrows = count;
			in.menu = (const char *const *)rows;
			in.nmenu = count;
			in.menu_sel = e->msel - first;
			in.menu_at = e->wstart + dir;
			in.menu_first = first;
			in.menu_total = e->cands.n;
		}
	}
	struct obuf o = {0};
	struct render_out ro;
	render(&o, &in, l->prev_row, &ro);
	l->prev_row = ro.cur_row;
	put(o.s, o.n);
	ob_free(&o);
	free(st);
	for (size_t i = 0; i < nrows; i++)
		free(rows[i]);
	free(rows);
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

static void quote(struct obuf *b, const char *s, size_t n) {
	ob_add(b, '\'');
	for (size_t i = 0; i < n; i++) {
		if (s[i] == '\'')
			ob_add(b, '\'');
		ob_add(b, s[i]);
	}
	ob_add(b, '\'');
}

static void keep_path(const char *word, struct obuf *got) {
	const char *base = strrchr(word, '/');
	if (!base || !base[1])
		return;
	base++;
	size_t bl = strlen(base);
	if (got->n < bl || memcmp(got->s, base, bl) ||
	    (got->n > bl && got->s[bl] != ' '))
		return;
	struct obuf o = {0};
	ob_adds(&o, word);
	ob_addn(&o, got->s + bl, got->n - bl);
	got->n = 0;
	ob_addn(got, o.s, o.n);
	ob_free(&o);
}

static int help_tome(struct line *l, struct shell *s) {
	char path[PATH_MAX];
	if (!l->cmdfile || shell_find_path(s, "tome", path, sizeof path) < 0)
		return 0;
	struct edit *e = &l->ed;
	struct obuf cmd = {0}, got = {0};
	ob_adds(&cmd, "tome --line ");
	quote(&cmd, e->buf.s + e->help_a, e->help_b - e->help_a);
	unlink(l->cmdfile);
	shell_run(s, cmd.s, cmd.n);
	int done = s->status != 1;
	if (take_cmdfile(l, &got) == 0 && got.n) {
		keep_path(e->help, &got);
		edit_replace(e, e->help_a, e->help_b, got.s, got.n);
		done = 1;
	}
	ob_free(&cmd);
	ob_free(&got);
	return done;
}

static void help(struct line *l, struct shell *s, const char *prompt) {
	draw(l, s, prompt, 1);
	puts_("\r\n");
	leave_raw(l);
	int status = s->status;
	if (!help_tome(l, s)) {
		struct obuf cmd = {0};
		quote(&cmd, l->ed.help, strlen(l->ed.help));
		ob_adds(&cmd, " --help 2>&1 | less");
		shell_run(s, cmd.s, cmd.n);
		ob_free(&cmd);
	}
	s->status = status;
	enter_raw(l);
	set_shape(l);
	l->prev_row = 0;
	term_size(l);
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

int line_read(struct line *l, struct shell *s, const char *plain_prompt,
              struct obuf *res) {
	struct edit *e = &l->ed;
	edit_reset(e);
	if (l->ran) {
		char mark[48];
		snprintf(mark, sizeof mark, "\x1b]133;D;%d\x1b\\", s->status);
		puts_(mark);
		l->ran = 0;
	}
	struct obuf got = {0};
	if (take_cmdfile(l, &got) == 0 && got.n)
		edit_replace(e, 0, 0, got.s, got.n);
	ob_free(&got);
	struct obuf marked = {0};
	ob_adds(&marked, "\x1b]133;A\x1b\\");
	ob_adds(&marked, plain_prompt);
	ob_adds(&marked, "\x1b]133;B\x1b\\");
	const char *prompt = marked.s;
	l->sh = s;
	if (!l->src.shell)
		sources_init(&l->src, s);
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sigemptyset(&sa.sa_mask);
	sa.sa_handler = on_winch;
	sigaction(SIGWINCH, &sa, NULL);
	history_load(&l->file);
	if (enter_raw(l) < 0) {
		ob_free(&marked);
		return LINE_EOF;
	}
	set_shape(l);
	term_size(l);
	l->prev_row = 0;
	mark_line_start(l->width);
	draw(l, s, prompt, 0);
	int result;
	for (;;) {
		struct edit_env env = env_of(l, s);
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
				term_size(l);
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
		if (used == 1 && buf[0] == '\n') {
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
		if (act == EDIT_SEARCH) {
			history_load(&l->file);
			env = env_of(l, s);
			edit_search_update(e, &env);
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
	ob_free(&marked);
	if (result == LINE_OK) {
		puts_("\x1b]133;C\x1b\\");
		l->ran = 1;
	}
	if (result != LINE_EOF)
		remember(l);
	if (result == LINE_OK) {
		res->n = 0;
		ob_addn(res, e->buf.s, e->buf.n);
		if (e->buf.n && e->buf.s[0] != ' ' && e->buf.s[0] != '\t')
			history_add(&l->file, e->buf.s, e->buf.n);
	}
	return result;
}
