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

static const struct ttome *tome_file(const struct comp_env *env,
                                     const char *name) {
	return env->tome ? env->tome(env->ctx, name) : NULL;
}

static int tome_takes_word(const struct ttome_piece *pc) {
	if (pc->sep != ' ')
		return 0;
	for (int k = 0; k < pc->arg.ntoks; k++)
		if (pc->arg.toks[k].kind == TTOME_HOLE)
			return 1;
	return 0;
}

static const struct ttome_piece *tome_flag(const struct ttome *t,
                                           const char *w) {
	for (int k = 0; k < t->npieces; k++) {
		const struct ttome_piece *pc = &t->pieces[k];
		for (int m = 0; pc->kind == TTOME_FLAG && m < pc->nnames; m++)
			if (strcmp(pc->names[m], w) == 0)
				return pc;
	}
	return NULL;
}

static int tome_words(const struct ttome *t, const char *w) {
	const struct ttome_piece *pc = t ? tome_flag(t, w) : NULL;
	return pc && tome_takes_word(pc) ? 2 : 1;
}

static void tome_flags_add(const struct ttome *t, const char *prefix,
                           struct cands *out) {
	size_t pl = strlen(prefix);
	for (int k = 0; t && k < t->npieces; k++) {
		const struct ttome_piece *pc = &t->pieces[k];
		if (pc->kind == TTOME_MODE && pc->head[0] == '-' &&
		    !strncmp(pc->head, prefix, pl))
			cands_add(out, pc->head, strlen(pc->head), pc->brief, 0);
		for (int m = 0; pc->kind == TTOME_FLAG && m < pc->nnames; m++)
			if (!strncmp(pc->names[m], prefix, pl))
				cands_add(out, pc->names[m], strlen(pc->names[m]), pc->brief,
				          0);
	}
}

static void words_add(const char *s, const char *prefix, struct cands *out) {
	size_t pl = strlen(prefix);
	while (*s) {
		s += strspn(s, " \t\n");
		size_t n = strcspn(s, " \t\n");
		if (n && n >= pl && !strncmp(s, prefix, pl))
			cands_add(out, s, n, NULL, 0);
		s += n;
	}
}

static const struct ttome_piece *
tome_type(const struct comp_env *env, const struct ttome *t, const char *type) {
	for (int pass = 0; pass < 2 && t; pass++) {
		for (int k = 0; k < t->npieces; k++)
			if (t->pieces[k].kind == TTOME_TYPE &&
			    !strcmp(t->pieces[k].head, type))
				return &t->pieces[k];
		const char *up = t->with ? t->with : t->parent;
		t = up ? tome_file(env, up) : NULL;
	}
	return NULL;
}

static void type_add(const struct comp_env *env, const struct ttome *t,
                     const char *type, const char *word, struct cands *out) {
	const struct ttome_piece *ty = tome_type(env, t, type);
	if (ty && ty->run) {
		if (env->run) {
			struct obuf o = {0};
			if (env->run(env->ctx, ty->run, &o) == 0)
				lines_add(o.s ? o.s : "", o.n, word, out);
			ob_free(&o);
		}
	} else if (ty && ty->values) {
		words_add(ty->values, word, out);
	} else if (!strcmp(type, "dir")) {
		files_add(env, word, FILES_DIRS, out);
	} else if (!strcmp(type, "user") || !strcmp(type, "host")) {
		if (env->names)
			env->names(env->ctx, type, word, out);
	} else if (strcmp(type, "number") && strcmp(type, "port")) {
		files_add(env, word, FILES_ALL, out);
	}
}

static int flag_arg_hole(const struct ttome_pattern *p, int tok) {
	if (tok < 1 || p->toks[tok - 1].kind != TTOME_LIT)
		return 0;
	const char *lit = p->toks[tok - 1].text;
	size_t n = strlen(lit);
	while (n && lit[n - 1] == ' ')
		n--;
	size_t s = n;
	while (s && !strchr(" [\n", lit[s - 1]))
		s--;
	return s < n && lit[s] == '-';
}

static const char *usage_hole(const struct ttome *t, int pos) {
	const struct ttome_pattern *p = &t->usage;
	const char *last = NULL;
	int many = 0;
	for (int k = 0; k < p->ntoks; k++) {
		if (p->toks[k].kind != TTOME_HOLE || flag_arg_hole(p, k))
			continue;
		if (pos-- == 0)
			return p->toks[k].type;
		last = p->toks[k].type;
		many = (k + 1 < p->ntoks && p->toks[k + 1].kind == TTOME_REPEAT) ||
		       (k + 2 < p->ntoks && p->toks[k + 1].kind == TTOME_CLOSE &&
		        p->toks[k + 2].kind == TTOME_REPEAT);
	}
	return many ? last : NULL;
}

static void tome_args(const struct comp_env *env, const struct ttome *t,
                      char **words, int n, const char *word, const char *subs,
                      struct cands *out) {
	const struct ttome_piece *pc = n > 0 ? tome_flag(t, words[n - 1]) : NULL;
	if (pc && tome_takes_word(pc)) {
		for (int k = 0; k < pc->arg.ntoks; k++)
			if (pc->arg.toks[k].kind == TTOME_HOLE) {
				type_add(env, t, pc->arg.toks[k].type, word, out);
				break;
			}
		return;
	}
	int pos = 0, dashdash = 0;
	for (int i = 0; i < n; i++) {
		if (!dashdash && !strcmp(words[i], "--"))
			dashdash = 1;
		else if (!dashdash && words[i][0] == '-')
			i += tome_words(t, words[i]) - 1;
		else
			pos++;
	}
	if (!dashdash && word[0] == '-') {
		tome_flags_add(t, word, out);
		return;
	}
	if (subs && pos == 0 && env->subs)
		env->subs(env->ctx, subs, word, out);
	const char *type = usage_hole(t, pos);
	if (type)
		type_add(env, t, type, word, out);
}

static void troff_add(const struct comp_env *env, const char *name,
                      const char *prefix, struct cands *out) {
	if (env->man)
		tome_flags_add(env->man(env->ctx, name), prefix, out);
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
	const struct ttome *t = NULL;
	int at = 1;
	if (n > 1 && words[1][0] != '-') {
		struct obuf two = {0};
		ob_adds(&two, cmd);
		ob_add(&two, ' ');
		ob_adds(&two, words[1]);
		t = tome_file(env, two.s);
		ob_free(&two);
		at = t ? 2 : 1;
	}
	if (!t)
		t = tome_file(env, cmd);
	if (t) {
		tome_args(env, t, words + at, n - at, word, at == 1 ? cmd : NULL, out);
		return;
	}
	struct tconf *g = env->spec ? xmalloc(sizeof *g) : NULL;
	if (!g || env->spec(env->ctx, cmd, g) < 0) {
		free(g);
		if (word[0] == '-')
			troff_add(env, cmd, word, out);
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
				ob_add(&page, ' ');
				ob_adds(&page, sub);
			}
			troff_add(env, page.s, word, out);
			if (sub && out->n == before)
				troff_add(env, cmd, word, out);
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
	int k = 0, wk = -1;
	const struct ttome *wt = NULL;
	while (k < s.n && wrapper(s.words[k])) {
		wt = tome_file(env, s.words[k]);
		wk = k++;
		while (k < s.n && (s.words[k][0] == '-' || is_assign(s.words[k])))
			k += s.words[k][0] == '-' ? tome_words(wt, s.words[k]) : 1;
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
	} else if (wt && (k > s.n || (k == s.n && word[0] == '-'))) {
		tome_args(env, wt, s.words + wk + 1, s.n - wk - 1, word, NULL, out);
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
