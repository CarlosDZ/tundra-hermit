#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "arena.h"
#include "prompt.h"

#define HEAD_MAX 4096
#define GIT_DEPTH 64

static int hole(const char *name, size_t n, const struct prompt_in *in,
                struct obuf *val, const char **color) {
	*color = "";
	if (n == 4 && !memcmp(name, "user", 4)) {
		ob_adds(val, in->user ? in->user : "");
		*color = in->root ? "\x1b[31m" : "\x1b[32m";
	} else if (n == 4 && !memcmp(name, "host", 4)) {
		ob_adds(val, in->host ? in->host : "");
		*color = "\x1b[32m";
	} else if (n == 3 && !memcmp(name, "dir", 3)) {
		ob_adds(val, in->dir ? in->dir : "");
		*color = "\x1b[34m";
	} else if (n == 3 && !memcmp(name, "git", 3)) {
		ob_adds(val, in->git ? in->git : "");
		*color = "\x1b[36m";
	} else if (n == 6 && !memcmp(name, "status", 6)) {
		if (in->status) {
			char buf[16];
			snprintf(buf, sizeof buf, "%d", in->status);
			ob_adds(val, buf);
		}
		*color = "\x1b[31m";
	} else if (n > 5 && !memcmp(name, "mark ", 5)) {
		ob_addn(val, name + 5, n - 5);
		*color = in->status ? "\x1b[31m" : "";
	} else if (n > 3 && !memcmp(name, "fn ", 3)) {
		char fname[128];
		size_t k = n - 3;
		if (k >= sizeof fname || !in->fn)
			return 1;
		memcpy(fname, name + 3, k);
		fname[k] = '\0';
		struct obuf o = {0};
		if (in->fn(in->ctx, fname, &o) == 0 && o.n) {
			size_t len = strcspn(o.s, "\n");
			while (len > 0 && (o.s[len - 1] == ' ' || o.s[len - 1] == '\t' ||
			                   o.s[len - 1] == '\r'))
				len--;
			for (size_t i = 0; i < len; i++)
				if (((unsigned char)o.s[i] >= 0x20 && o.s[i] != 0x7f) ||
				    o.s[i] == 0x1b)
					ob_add(val, o.s[i]);
		}
		ob_free(&o);
	} else {
		return 0;
	}
	return 1;
}

void prompt_expand(const char *tmpl, const struct prompt_in *in,
                   struct obuf *out) {
	const char *p = tmpl;
	ob_adds(out, "\x1b[1m");
	while (*p) {
		const char *close = *p == '{' ? strchr(p, '}') : NULL;
		if (!close) {
			ob_add(out, *p++);
			continue;
		}
		struct obuf val = {0};
		const char *color;
		if (!hole(p + 1, (size_t)(close - p - 1), in, &val, &color)) {
			ob_addn(out, p, (size_t)(close - p + 1));
		} else if (val.n) {
			ob_adds(out, color);
			ob_addn(out, val.s, val.n);
			if (*color)
				ob_adds(out, "\x1b[39m");
		} else {
			char open = p > tmpl ? p[-1] : 0;
			if (out->n && out->s[out->n - 1] == open &&
			    ((open == '(' && close[1] == ')') ||
			     (open == '[' && close[1] == ']'))) {
				out->n--;
				close++;
			}
			if (close[1] == ' ')
				close++;
		}
		ob_free(&val);
		p = close + 1;
	}
	ob_adds(out, "\x1b[0m");
}

void prompt_dir(const char *pwd, const char *home, struct obuf *out) {
	size_t hl = home ? strlen(home) : 0;
	while (hl > 1 && home[hl - 1] == '/')
		hl--;
	if (pwd && hl > 1 && !strncmp(pwd, home, hl) &&
	    (pwd[hl] == '\0' || pwd[hl] == '/')) {
		ob_add(out, '~');
		ob_adds(out, pwd + hl);
		return;
	}
	ob_adds(out, pwd ? pwd : "");
}

static int read_small(const char *path, char *buf, size_t n) {
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	ssize_t r = read(fd, buf, n - 1);
	close(fd);
	if (r < 0)
		return -1;
	buf[r] = '\0';
	return 0;
}

int git_branch(const char *dir, struct obuf *out) {
	if (!dir || dir[0] != '/')
		return -1;
	char *path = xstrdup(dir);
	size_t len = strlen(path);
	char *buf = xmalloc(HEAD_MAX);
	int rc = -1;
	for (int depth = 0; depth < GIT_DEPTH; depth++) {
		struct obuf g = {0};
		ob_addn(&g, path, len);
		ob_adds(&g, len > 1 ? "/.git" : ".git");
		struct stat st;
		if (stat(g.s, &st) == 0) {
			struct obuf head = {0};
			if (S_ISDIR(st.st_mode)) {
				ob_adds(&head, g.s);
			} else if (S_ISREG(st.st_mode) &&
			           read_small(g.s, buf, HEAD_MAX) == 0 &&
			           !strncmp(buf, "gitdir: ", 8)) {
				char *target = buf + 8;
				target[strcspn(target, "\r\n")] = '\0';
				if (target[0] != '/') {
					ob_addn(&head, path, len);
					if (len > 1)
						ob_add(&head, '/');
				}
				ob_adds(&head, target);
			}
			if (head.n) {
				ob_adds(&head, "/HEAD");
				if (read_small(head.s, buf, HEAD_MAX) == 0) {
					buf[strcspn(buf, "\r\n")] = '\0';
					if (!strncmp(buf, "ref: ", 5)) {
						const char *ref = buf + 5;
						if (!strncmp(ref, "refs/heads/", 11))
							ref += 11;
						ob_adds(out, ref);
						rc = 0;
					} else if (strlen(buf) >= 7) {
						ob_addn(out, buf, 7);
						rc = 0;
					}
				}
			}
			ob_free(&head);
			ob_free(&g);
			break;
		}
		ob_free(&g);
		if (len <= 1)
			break;
		while (len > 1 && path[len - 1] != '/')
			len--;
		if (len > 1)
			len--;
		path[len] = '\0';
	}
	free(buf);
	free(path);
	return rc;
}
