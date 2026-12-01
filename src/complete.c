#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "arena.h"
#include "complete.h"

#define WORDS_MAX 64

void cands_add(struct cands *c, const char *text, size_t n, const char *desc,
               int dir) {
	if (c->n == c->cap) {
		c->cap = c->cap ? c->cap * 2 : 16;
		c->v = xrealloc(c->v, c->cap * sizeof *c->v);
	}
	struct cand *x = &c->v[c->n++];
	x->text = xmalloc(n + 1);
	memcpy(x->text, text, n);
	x->text[n] = '\0';
	x->desc = desc && *desc ? xstrdup(desc) : NULL;
	x->dir = dir;
	x->raw = 0;
}

void cands_clear(struct cands *c) {
	for (size_t i = 0; i < c->n; i++) {
		free(c->v[i].text);
		free(c->v[i].desc);
	}
	c->n = 0;
}

void cands_free(struct cands *c) {
	cands_clear(c);
	free(c->v);
	c->v = NULL;
	c->cap = 0;
}

static int cand_cmp(const void *a, const void *b) {
	return strcmp(((const struct cand *)a)->text,
	              ((const struct cand *)b)->text);
}

static void cands_finish(struct cands *c) {
	if (c->n < 2)
		return;
	qsort(c->v, c->n, sizeof *c->v, cand_cmp);
	size_t k = 1;
	for (size_t i = 1; i < c->n; i++) {
		if (strcmp(c->v[i].text, c->v[k - 1].text) == 0) {
			if (!c->v[k - 1].desc) {
				c->v[k - 1].desc = c->v[i].desc;
				c->v[i].desc = NULL;
			}
			free(c->v[i].text);
			free(c->v[i].desc);
			continue;
		}
		c->v[k++] = c->v[i];
	}
	c->n = k;
}

void comp_escape(const char *s, struct obuf *out) {
	for (const char *p = s; *p; p++) {
		if (strchr(" \t\n'\"\\$`|&;<>(){}*?[]", *p) || (*p == '#' && p == s))
			ob_add(out, '\\');
		ob_add(out, *p);
	}
}

size_t comp_common(const struct cands *c) {
	if (c->n == 0)
		return 0;
	size_t n = strlen(c->v[0].text);
	for (size_t i = 1; i < c->n; i++) {
		size_t k = 0;
		while (k < n && c->v[i].text[k] == c->v[0].text[k])
			k++;
		n = k;
	}
	while (n > 0 && ((unsigned char)c->v[0].text[n] & 0xC0) == 0x80)
		n--;
	return n;
}

struct scan {
	char *words[WORDS_MAX];
	int n;
	size_t start;
	struct obuf cur;
	int redir;
};

static int sep_char(char c) { return c && strchr(";|&\n()", c) != NULL; }

static int is_assign(const char *w) {
	const char *eq = strchr(w, '=');
	if (!eq || eq == w || isdigit((unsigned char)w[0]))
		return 0;
	for (const char *p = w; p < eq; p++)
		if (!isalnum((unsigned char)*p) && *p != '_')
			return 0;
	return 1;
}

static void push_word(struct scan *s, int redir_word) {
	char *w = xstrdup(s->cur.s ? s->cur.s : "");
	s->cur.n = 0;
	if (s->cur.s)
		s->cur.s[0] = '\0';
	if (redir_word) {
		free(w);
		return;
	}
	static const char *const kws[] = {"if", "while", "else", "!", "{", "}"};
	if (s->n == 0) {
		for (size_t i = 0; i < sizeof kws / sizeof kws[0]; i++)
			if (strcmp(w, kws[i]) == 0) {
				free(w);
				return;
			}
		if (is_assign(w)) {
			free(w);
			return;
		}
	}
	if (s->n < WORDS_MAX)
		s->words[s->n++] = w;
	else
		free(w);
}

static void reset_words(struct scan *s) {
	for (int i = 0; i < s->n; i++)
		free(s->words[i]);
	s->n = 0;
}

static void scan_line(const char *buf, size_t cur, struct scan *s) {
	memset(s, 0, sizeof *s);
	ob_adds(&s->cur, "");
	int in = 0, redir = 0;
	char q = 0;
	s->start = cur;
	for (size_t i = 0; i < cur; i++) {
		char c = buf[i];
		if (q) {
			if (c == q)
				q = 0;
			else if (q == '"' && c == '\\' && i + 1 < cur)
				ob_add(&s->cur, buf[++i]);
			else
				ob_add(&s->cur, c);
			continue;
		}
		if (c == '\\') {
			if (i + 1 < cur && buf[i + 1] == '\n') {
				i++;
				continue;
			}
			if (!in) {
				in = 1;
				s->start = i;
			}
			if (i + 1 < cur)
				ob_add(&s->cur, buf[++i]);
			continue;
		}
		if (c == ' ' || c == '\t' || sep_char(c) || c == '<' || c == '>') {
			if (in) {
				push_word(s, redir);
				redir = 0;
			}
			in = 0;
			if (sep_char(c)) {
				reset_words(s);
				redir = 0;
			} else if (c == '<' || c == '>') {
				redir = 1;
				while (i + 1 < cur && strchr("<>&-", buf[i + 1]))
					i++;
			}
			continue;
		}
		if (!in) {
			in = 1;
			s->start = i;
		}
		if (c == '\'' || c == '"')
			q = c;
		else
			ob_add(&s->cur, c);
	}
	if (!in) {
		s->start = cur;
		s->cur.n = 0;
		s->cur.s[0] = '\0';
	}
	s->redir = redir;
}

void comp_word(const char *buf, size_t start, size_t cur, struct obuf *out) {
	struct scan s;
	scan_line(buf, cur, &s);
	(void)start;
	ob_adds(out, s.cur.s ? s.cur.s : "");
	reset_words(&s);
	ob_free(&s.cur);
}

int comp_command_word(const char *buf, size_t cur, size_t *start) {
	struct scan s;
	scan_line(buf, cur, &s);
	int ok = s.n == 0 && s.start < cur && !s.redir;
	for (size_t i = s.start; ok && i < cur; i++)
		if (strchr("'\"\\$`", buf[i]))
			ok = 0;
	*start = s.start;
	reset_words(&s);
	ob_free(&s.cur);
	return ok;
}

static void name_desc(const char *v, struct obuf *name, const char **desc) {
	size_t n = strcspn(v, " \t");
	name->n = 0;
	ob_addn(name, v, n);
	const char *d = v + n;
	while (*d == ' ' || *d == '\t')
		d++;
	*desc = d;
}

static int block_is(const struct tconf *g, int b, const char *name) {
	if (name == NULL)
		return b < 0;
	return b >= 0 && strcmp(g->blocks[b].name, name) == 0;
}

static int spec_has(const struct tconf *g, const char *block, const char *key) {
	for (int i = 0; i < g->n; i++)
		if (block_is(g, g->items[i].block, block) &&
		    strcmp(g->items[i].key, key) == 0)
			return 1;
	return 0;
}

static const char *spec_value(const struct tconf *g, const char *block,
                              const char *key) {
	for (int i = 0; i < g->n; i++)
		if (block_is(g, g->items[i].block, block) &&
		    strcmp(g->items[i].key, key) == 0)
			return g->items[i].value;
	return NULL;
}

static int spec_is_sub(const struct tconf *g, const char *block,
                       const char *word) {
	struct obuf name = {0};
	int hit = 0;
	for (int i = 0; i < g->n && !hit; i++) {
		if (!block_is(g, g->items[i].block, block) ||
		    strcmp(g->items[i].key, "sub") != 0)
			continue;
		const char *d;
		name_desc(g->items[i].value, &name, &d);
		hit = strcmp(name.s, word) == 0;
	}
	ob_free(&name);
	return hit;
}

static void spec_add(const struct tconf *g, const char *block, const char *key,
                     const char *prefix, struct cands *out) {
	struct obuf name = {0};
	size_t pl = strlen(prefix);
	for (int i = 0; i < g->n; i++) {
		if (!block_is(g, g->items[i].block, block) ||
		    strcmp(g->items[i].key, key) != 0)
			continue;
		const char *d;
		name_desc(g->items[i].value, &name, &d);
		if (strncmp(name.s, prefix, pl) == 0)
			cands_add(out, name.s, name.n, d, 0);
	}
	ob_free(&name);
}

static void lines_add(const char *s, size_t n, const char *prefix,
                      struct cands *out) {
	size_t pl = strlen(prefix), start = 0;
	for (size_t i = 0; i <= n; i++) {
		if (i < n && s[i] != '\n')
			continue;
		size_t a = start, b = i;
		while (a < b && (s[a] == ' ' || s[a] == '\t'))
			a++;
		while (b > a &&
		       (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r'))
			b--;
		if (b > a && b - a >= pl && strncmp(s + a, prefix, pl) == 0)
			cands_add(out, s + a, b - a, NULL, 0);
		start = i + 1;
	}
}

static void files_add(const struct comp_env *env, const char *word, int which,
                      struct cands *out) {
	if (!env->files)
		return;
	const char *slash = strrchr(word, '/');
	struct obuf dir = {0};
	const char *base = word;
	if (slash) {
		ob_addn(&dir, word, (size_t)(slash - word) + 1);
		base = slash + 1;
	}
	struct cands names = {0};
	env->files(env->ctx, dir.s ? dir.s : "", base, which, &names);
	for (size_t i = 0; i < names.n; i++) {
		struct obuf full = {0};
		ob_addn(&full, dir.s ? dir.s : "", dir.n);
		ob_adds(&full, names.v[i].text);
		if (names.v[i].dir)
			ob_add(&full, '/');
		cands_add(out, full.s, full.n, NULL, names.v[i].dir);
		ob_free(&full);
	}
	cands_free(&names);
	ob_free(&dir);
}

static void man_add(const struct comp_env *env, const char *name,
                    const char *prefix, struct cands *out) {
	if (!env->man)
		return;
	struct obuf text = {0};
	if (env->man(env->ctx, name, &text) == 0 && text.n) {
		struct cands all = {0};
		man_options(text.s, text.n, &all);
		size_t pl = strlen(prefix);
		for (size_t i = 0; i < all.n; i++)
			if (strncmp(all.v[i].text, prefix, pl) == 0)
				cands_add(out, all.v[i].text, strlen(all.v[i].text),
				          all.v[i].desc, 0);
		cands_free(&all);
	}
	ob_free(&text);
}

static int wrapper(const char *w) {
	static const char *const wr[] = {"sudo", "doas",  "command", "builtin",
	                                 "exec", "nohup", "env",     "time"};
	for (size_t i = 0; i < sizeof wr / sizeof wr[0]; i++)
		if (strcmp(w, wr[i]) == 0)
			return 1;
	return 0;
}

static void complete_args(const struct comp_env *env, char **words, int n,
                          const char *word, struct cands *out) {
	const char *cmd = words[0];
	if (strcmp(cmd, "cd") == 0 || strcmp(cmd, "pushd") == 0) {
		files_add(env, word, FILES_DIRS, out);
		return;
	}
	struct tconf *g = env->spec ? xmalloc(sizeof *g) : NULL;
	if (!g || env->spec(env->ctx, cmd, g) < 0) {
		free(g);
		if (word[0] == '-')
			man_add(env, cmd, word, out);
		else
			files_add(env, word, FILES_ALL, out);
		return;
	}
	const char *sub = NULL;
	int after_sub = 0;
	for (int i = 1; i < n; i++) {
		if (words[i][0] == '-')
			continue;
		if (!sub && spec_is_sub(g, NULL, words[i]))
			sub = words[i];
		else if (sub)
			after_sub++;
	}
	int has_subs = spec_has(g, NULL, "sub");
	if (word[0] == '-') {
		size_t before = out->n;
		spec_add(g, sub, "option", word, out);
		if (out->n == before) {
			struct obuf page = {0};
			ob_adds(&page, cmd);
			if (sub) {
				ob_add(&page, '-');
				ob_adds(&page, sub);
			}
			man_add(env, page.s, word, out);
			if (sub && out->n == before)
				man_add(env, cmd, word, out);
			ob_free(&page);
		}
	} else if (!sub && has_subs) {
		spec_add(g, NULL, "sub", word, out);
	} else {
		const char *blk = sub;
		if (blk && after_sub == 0 && spec_has(g, blk, "sub"))
			spec_add(g, blk, "sub", word, out);
		const char *run = spec_value(g, blk, "run");
		if (run && env->run) {
			struct obuf o = {0};
			if (env->run(env->ctx, run, &o) == 0)
				lines_add(o.s ? o.s : "", o.n, word, out);
			ob_free(&o);
		}
		const char *files = spec_value(g, blk, "files");
		int want = files ? strcmp(files, "no") != 0
		                 : !run && !(blk && spec_has(g, blk, "sub"));
		if (want)
			files_add(env, word,
			          files && strcmp(files, "dirs") == 0 ? FILES_DIRS
			                                              : FILES_ALL,
			          out);
	}
	free(g);
}

size_t complete(const char *buf, size_t cur, const struct comp_env *env,
                struct cands *out, size_t *start) {
	struct scan s;
	scan_line(buf, cur, &s);
	*start = s.start;
	const char *word = s.cur.s ? s.cur.s : "";
	int k = 0;
	while (k < s.n && wrapper(s.words[k])) {
		k++;
		while (k < s.n && (s.words[k][0] == '-' || is_assign(s.words[k])))
			k++;
	}
	if (word[0] == '$' && !strchr(word, '/')) {
		if (env->variables) {
			struct cands names = {0};
			const char *p = word[1] == '{' ? word + 2 : word + 1;
			env->variables(env->ctx, p, &names);
			for (size_t i = 0; i < names.n; i++) {
				struct obuf t = {0};
				ob_adds(&t, word[1] == '{' ? "${" : "$");
				ob_adds(&t, names.v[i].text);
				if (word[1] == '{')
					ob_add(&t, '}');
				cands_add(out, t.s, t.n, NULL, 0);
				out->v[out->n - 1].raw = 1;
				ob_free(&t);
			}
			cands_free(&names);
		}
	} else if (s.redir) {
		files_add(env, word, FILES_ALL, out);
	} else if (k >= s.n) {
		if (strchr(word, '/'))
			files_add(env, word, FILES_EXEC, out);
		else if (env->commands)
			env->commands(env->ctx, word, out);
	} else {
		complete_args(env, s.words + k, s.n - k, word, out);
	}
	cands_finish(out);
	reset_words(&s);
	ob_free(&s.cur);
	return out->n;
}

static void clean_troff(const char *s, size_t n, struct obuf *out) {
	for (size_t i = 0; i < n; i++) {
		if (s[i] != '\\' || i + 1 >= n) {
			ob_add(out, s[i]);
			continue;
		}
		char c = s[++i];
		if (c == '-' || c == 'e' || c == '\\') {
			ob_add(out, c == '-' ? '-' : '\\');
		} else if (c == 'f') {
			if (i + 1 < n && s[i + 1] == '(')
				i += 3;
			else if (i + 1 < n && s[i + 1] == '[') {
				while (i < n && s[i] != ']')
					i++;
			} else
				i++;
		} else if (c == '(') {
			if (i + 2 < n && s[i + 1] == 'e' && s[i + 2] == 'm')
				ob_add(out, '-');
			i += 2;
		} else if (c == '&' || c == '%' || c == '|' || c == '^') {
		} else if (c == ' ') {
			ob_add(out, ' ');
		} else if (c == '*') {
			if (i + 1 < n && s[i + 1] == '(')
				i += 3;
			else
				i++;
		}
	}
}

static int opt_char(char c) {
	return isalnum((unsigned char)c) || c == '-' || c == '_';
}

static size_t tag_options(const char *t, struct cands *out) {
	size_t added = 0;
	const char *p = t;
	while (*p) {
		while (*p && (*p == ' ' || *p == ',' || *p == '\t' || *p == '|' ||
		              *p == '[' || *p == '"'))
			p++;
		const char *w = p;
		while (*p && *p != ' ' && *p != ',' && *p != '\t' && *p != '|')
			p++;
		if (w[0] != '-' || !(isalnum((unsigned char)w[1]) ||
		                     (w[1] == '-' && isalnum((unsigned char)w[2]))))
			continue;
		size_t k = 1;
		while (w + k < p && opt_char(w[k]))
			k++;
		int dup = 0;
		for (size_t i = 0; i < out->n && !dup; i++)
			dup = strlen(out->v[i].text) == k &&
			      strncmp(out->v[i].text, w, k) == 0;
		if (!dup) {
			cands_add(out, w, k, NULL, 0);
			added++;
		}
	}
	return added;
}

static void set_desc(struct cands *out, size_t from, const char *text) {
	char d[64];
	size_t k = 0;
	while (*text == ' ')
		text++;
	for (; text[k] && k + 1 < sizeof d; k++) {
		if (text[k] == '.' && k > 0 && isalnum((unsigned char)text[k - 1]) &&
		    (text[k + 1] == ' ' || !text[k + 1]))
			break;
		d[k] = text[k];
	}
	d[k] = '\0';
	for (size_t i = from; i < out->n; i++)
		if (!out->v[i].desc && k)
			out->v[i].desc = xstrdup(d);
}

static void mdoc_tag(const char *t, struct obuf *opt) {
	const char *p = t;
	while (*p) {
		while (*p == ' ')
			p++;
		if (!strncmp(p, "Fl ", 3) || !strncmp(p, "Fl\t", 3)) {
			p += 3;
			while (*p == ' ')
				p++;
			if (opt->n)
				ob_add(opt, ' ');
			ob_add(opt, '-');
			while (*p && *p != ' ')
				ob_add(opt, *p++);
		} else {
			while (*p && *p != ' ')
				p++;
		}
	}
}

void man_options(const char *s, size_t n, struct cands *out) {
	struct obuf line = {0}, tag = {0};
	int tag_next = 0, want_desc = 0;
	size_t from = 0;
	size_t start = 0;
	for (size_t i = 0; i <= n; i++) {
		if (i < n && s[i] != '\n')
			continue;
		line.n = 0;
		clean_troff(s + start, i - start, &line);
		ob_add(&line, '\0');
		start = i + 1;
		const char *l = line.s;
		if (!strncmp(l, ".TP", 3) || !strncmp(l, ".TQ", 3)) {
			tag_next = 1;
			continue;
		}
		const char *t = NULL;
		tag.n = 0;
		if (!strncmp(l, ".IP ", 4)) {
			t = l + 4;
		} else if (!strncmp(l, ".It ", 4)) {
			mdoc_tag(l + 4, &tag);
			ob_add(&tag, '\0');
			t = tag.s;
		} else if (tag_next && l[0] != '\0') {
			tag_next = 0;
			t = l;
			if (l[0] == '.') {
				t = l + 1;
				while (*t && *t != ' ')
					t++;
			}
		}
		if (t) {
			from = out->n;
			want_desc = tag_options(t, out) > 0;
			continue;
		}
		if (want_desc && l[0] && l[0] != '.' && l[0] != '\'') {
			set_desc(out, from, l);
			want_desc = 0;
		}
	}
	ob_free(&line);
	ob_free(&tag);
}
