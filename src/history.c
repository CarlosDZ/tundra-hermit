#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "arena.h"
#include "history.h"

#define HIST_TRIM_BYTES (1 << 20)
#define HIST_KEEP 10000
#define HIST_READ_MAX (64 << 20)

void hist_escape(const char *s, size_t n, struct obuf *out) {
	for (size_t i = 0; i < n; i++) {
		if (s[i] == '\\')
			ob_adds(out, "\\\\");
		else if (s[i] == '\n')
			ob_adds(out, "\\n");
		else
			ob_add(out, s[i]);
	}
}

void hist_unescape(const char *s, size_t n, struct obuf *out) {
	for (size_t i = 0; i < n; i++) {
		if (s[i] == '\\' && i + 1 < n) {
			i++;
			ob_add(out, s[i] == 'n' ? '\n' : s[i]);
		} else {
			ob_add(out, s[i]);
		}
	}
}

static int ci_find(const char *hay, const char *needle, size_t n) {
	for (; *hay; hay++) {
		size_t i = 0;
		while (i < n && hay[i] &&
		       tolower((unsigned char)hay[i]) ==
		           tolower((unsigned char)needle[i]))
			i++;
		if (i == n)
			return 1;
	}
	return n == 0;
}

int hist_match(const char *entry, const char *query) {
	const char *q = query;
	for (;;) {
		while (*q == ' ')
			q++;
		if (!*q)
			return 1;
		const char *e = q;
		while (*e && *e != ' ')
			e++;
		if (!ci_find(entry, q, (size_t)(e - q)))
			return 0;
		q = e;
	}
}

static int listed(const char **out, size_t n, const char *s) {
	for (size_t i = 0; i < n; i++)
		if (strcmp(out[i], s) == 0)
			return 1;
	return 0;
}

size_t hist_search(const struct hist_lists *l, const char *query,
                   const char **out, size_t max) {
	size_t k = 0;
	for (int pass = 0; pass < 2; pass++) {
		char *const *v = pass ? l->all : l->session;
		size_t n = pass ? l->nall : l->nsession;
		for (size_t i = n; i-- > 0 && k < max;) {
			const char *s = v[i];
			if (*s && hist_match(s, query) && !listed(out, k, s))
				out[k++] = s;
		}
	}
	return k;
}

const char *hist_hint(const struct hist_lists *l, const char *text, size_t n) {
	if (n == 0)
		return NULL;
	for (int pass = 0; pass < 2; pass++) {
		char *const *v = pass ? l->all : l->session;
		size_t cnt = pass ? l->nall : l->nsession;
		for (size_t i = cnt; i-- > 0;)
			if (strlen(v[i]) > n && strncmp(v[i], text, n) == 0)
				return v[i] + n;
	}
	return NULL;
}

static void last_word(const char *cmd, struct obuf *out) {
	const char *start = NULL, *end = NULL;
	char q = 0;
	for (const char *p = cmd; *p; p++) {
		if (q) {
			if (*p == q)
				q = 0;
			end = p + 1;
			continue;
		}
		if (*p == ' ' || *p == '\t' || *p == '\n')
			continue;
		if (p == cmd || p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\n')
			start = p;
		if (*p == '\'' || *p == '"')
			q = *p;
		else if (*p == '\\' && p[1])
			p++;
		end = p + 1;
	}
	if (start && end > start)
		ob_addn(out, start, (size_t)(end - start));
}

int hist_bang(const struct hist_lists *l, const char *word, size_t n,
              struct obuf *out) {
	if (n < 2 || word[0] != '!')
		return 0;
	const char *last = l->nsession ? l->session[l->nsession - 1] : NULL;
	if (n == 2 && (word[1] == '!' || word[1] == '$')) {
		if (!last)
			return 0;
		size_t before = out->n;
		if (word[1] == '!')
			ob_adds(out, last);
		else
			last_word(last, out);
		return out->n > before;
	}
	const char *t = word + 1;
	size_t tn = n - 1;
	if (!isalnum((unsigned char)t[0]) && !strchr("./_~-", t[0]))
		return 0;
	for (int pass = 0; pass < 2; pass++) {
		char *const *v = pass ? l->all : l->session;
		size_t cnt = pass ? l->nall : l->nsession;
		for (size_t i = cnt; i-- > 0;) {
			if (strncmp(v[i], t, tn) == 0) {
				ob_adds(out, v[i]);
				return 1;
			}
		}
	}
	return 0;
}

void history_init(struct history *h, const char *home) {
	memset(h, 0, sizeof *h);
	h->trim_bytes = HIST_TRIM_BYTES;
	h->keep = HIST_KEEP;
	if (!home || !*home)
		return;
	static const char tail[] = "/.local/state/tundra/hermit/history";
	h->path = xmalloc(strlen(home) + sizeof tail);
	strcpy(h->path, home);
	strcat(h->path, tail);
}

void history_free(struct history *h) {
	free(h->path);
	sl_free(&h->all);
	memset(h, 0, sizeof *h);
}

static void mkdirs(const char *path) {
	char *p = xstrdup(path);
	for (char *s = p + 1; *s; s++) {
		if (*s != '/')
			continue;
		*s = '\0';
		mkdir(p, 0700);
		*s = '/';
	}
	free(p);
}

static int read_from(int fd, struct obuf *b) {
	char buf[8192];
	for (;;) {
		ssize_t r = read(fd, buf, sizeof buf);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0)
			return -1;
		if (r == 0 || b->n + (size_t)r > HIST_READ_MAX)
			return 0;
		ob_addn(b, buf, (size_t)r);
	}
}

int history_load(struct history *h) {
	if (!h->path)
		return -1;
	int fd = open(h->path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return errno == ENOENT ? 0 : -1;
	struct stat st;
	if (fstat(fd, &st) < 0) {
		close(fd);
		return -1;
	}
	if (st.st_dev != h->dev || st.st_ino != h->ino || st.st_size < h->off) {
		sl_clear(&h->all);
		h->off = 0;
		h->dev = st.st_dev;
		h->ino = st.st_ino;
	}
	struct obuf b = {0}, e = {0};
	int rc = -1;
	if (lseek(fd, h->off, SEEK_SET) >= 0 && read_from(fd, &b) == 0) {
		size_t start = 0;
		for (size_t i = 0; i < b.n; i++) {
			if (b.s[i] != '\n')
				continue;
			if (i > start) {
				e.n = 0;
				hist_unescape(b.s + start, i - start, &e);
				sl_push(&h->all, e.s, e.n);
			}
			start = i + 1;
		}
		h->off += (off_t)start;
		rc = 0;
	}
	ob_free(&b);
	ob_free(&e);
	close(fd);
	return rc;
}

static int same_file(int fd, const char *path) {
	struct stat a, b;
	return fstat(fd, &a) == 0 && stat(path, &b) == 0 && a.st_dev == b.st_dev &&
	       a.st_ino == b.st_ino;
}

struct span {
	const char *s;
	size_t n;
};

static uint64_t hash(const char *s, size_t n) {
	uint64_t x = 1469598103934665603ULL;
	for (size_t i = 0; i < n; i++)
		x = (x ^ (unsigned char)s[i]) * 1099511628211ULL;
	return x;
}

static int keep_unique(struct span *slots, size_t cap, struct span s) {
	size_t i = hash(s.s, s.n) & (cap - 1);
	while (slots[i].s) {
		if (slots[i].n == s.n && memcmp(slots[i].s, s.s, s.n) == 0)
			return 0;
		i = (i + 1) & (cap - 1);
	}
	slots[i] = s;
	return 1;
}

static void history_trim(struct history *h) {
	int fd = open(h->path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return;
	if (flock(fd, LOCK_EX) < 0 || !same_file(fd, h->path)) {
		close(fd);
		return;
	}
	struct stat st;
	struct obuf b = {0};
	if (fstat(fd, &st) < 0 || (size_t)st.st_size <= h->trim_bytes ||
	    read_from(fd, &b) < 0) {
		ob_free(&b);
		close(fd);
		return;
	}
	size_t nl = 0;
	for (size_t i = 0; i < b.n; i++)
		nl += b.s[i] == '\n';
	struct span *lines = xmalloc((nl + 1) * sizeof *lines);
	size_t k = 0, start = 0;
	for (size_t i = 0; i < b.n; i++) {
		if (b.s[i] != '\n')
			continue;
		if (i > start)
			lines[k++] = (struct span){b.s + start, i - start};
		start = i + 1;
	}
	size_t cap = 16;
	while (cap < h->keep * 2)
		cap *= 2;
	struct span *slots = xmalloc(cap * sizeof *slots);
	memset(slots, 0, cap * sizeof *slots);
	unsigned char *keep = xmalloc(k + 1);
	memset(keep, 0, k + 1);
	size_t kept = 0, bytes = 0;
	for (size_t i = k; i-- > 0 && kept < h->keep;) {
		if (bytes + lines[i].n + 1 > h->trim_bytes / 2)
			break;
		if (keep_unique(slots, cap, lines[i])) {
			keep[i] = 1;
			kept++;
			bytes += lines[i].n + 1;
		}
	}
	struct obuf out = {0};
	for (size_t i = 0; i < k; i++) {
		if (!keep[i])
			continue;
		ob_addn(&out, lines[i].s, lines[i].n);
		ob_add(&out, '\n');
	}
	char *tmp = xmalloc(strlen(h->path) + 32);
	sprintf(tmp, "%s.%ld.tmp", h->path, (long)getpid());
	int t = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (t >= 0) {
		ssize_t w = write(t, out.s ? out.s : "", out.n);
		int ok = w == (ssize_t)out.n && fsync(t) == 0;
		close(t);
		if (!ok || rename(tmp, h->path) < 0)
			unlink(tmp);
	}
	free(tmp);
	ob_free(&out);
	free(keep);
	free(slots);
	free(lines);
	ob_free(&b);
	close(fd);
}

int history_add(struct history *h, const char *cmd, size_t n) {
	if (!h->path || n == 0)
		return 0;
	struct obuf line = {0};
	hist_escape(cmd, n, &line);
	ob_add(&line, '\n');
	mkdirs(h->path);
	int rc = -1;
	off_t size = 0;
	for (int tries = 0; tries < 1000 && rc < 0; tries++) {
		int fd = open(h->path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
		if (fd < 0)
			break;
		if (flock(fd, LOCK_SH) < 0) {
			close(fd);
			break;
		}
		if (same_file(fd, h->path)) {
			ssize_t w = write(fd, line.s, line.n);
			struct stat st;
			if (w == (ssize_t)line.n && fstat(fd, &st) == 0) {
				size = st.st_size;
				rc = 0;
			} else {
				tries = 1000;
			}
		}
		close(fd);
	}
	ob_free(&line);
	if (rc == 0 && (size_t)size > h->trim_bytes)
		history_trim(h);
	return rc;
}
