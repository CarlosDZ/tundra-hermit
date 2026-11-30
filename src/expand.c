#include <ctype.h>
#include <fnmatch.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "expand.h"
#include "parse.h"

#define EXPAND_MAX 1000000
#define GLOB_DEPTH 64

enum { Q_HIDDEN = 1, Q_FILES = 2, Q_DIRS = 4 };

struct frag {
	char *s;
	char *m;
	size_t n;
};

struct flist {
	struct frag *v;
	size_t n, cap;
};

struct vals {
	char *const *v;
	size_t n;
	int set;
	char *own[1];
	char buf[32];
};

static int expand_part(struct expand *e, struct part *pt, int dq,
                       struct flist *out, int *quals);

static int efail(struct expand *e, const char *fmt, ...) {
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(e->err, sizeof e->err, fmt, ap);
	va_end(ap);
	return -1;
}

static void fl_add(struct expand *e, struct flist *l, struct frag f) {
	if (l->n == l->cap) {
		size_t cap = l->cap ? l->cap * 2 : 4;
		struct frag *v = arena_alloc(e->arena, cap * sizeof *v);
		if (l->n)
			memcpy(v, l->v, l->n * sizeof *v);
		l->v = v;
		l->cap = cap;
	}
	l->v[l->n++] = f;
}

static struct frag frag_make(struct expand *e, const char *s, size_t n,
                             int glob) {
	struct frag f;
	f.s = arena_alloc(e->arena, n + 1);
	f.m = arena_alloc(e->arena, n + 1);
	memcpy(f.s, s, n);
	memset(f.m, glob, n);
	f.n = n;
	return f;
}

static struct frag frag_cat(struct expand *e, struct frag a, struct frag b) {
	struct frag f;
	f.n = a.n + b.n;
	f.s = arena_alloc(e->arena, f.n + 1);
	f.m = arena_alloc(e->arena, f.n + 1);
	memcpy(f.s, a.s, a.n);
	memcpy(f.s + a.n, b.s, b.n);
	memcpy(f.m, a.m, a.n);
	memcpy(f.m + a.n, b.m, b.n);
	return f;
}

static struct frag join(struct expand *e, struct flist *l) {
	size_t n = 0;
	for (size_t i = 0; i < l->n; i++)
		n += l->v[i].n + (i > 0);
	struct frag f = frag_make(e, "", 0, 0);
	f.s = arena_alloc(e->arena, n + 1);
	f.m = arena_alloc(e->arena, n + 1);
	size_t k = 0;
	for (size_t i = 0; i < l->n; i++) {
		if (i)
			f.s[k++] = ' ';
		memcpy(f.s + k, l->v[i].s, l->v[i].n);
		memcpy(f.m + k, l->v[i].m, l->v[i].n);
		k += l->v[i].n;
	}
	f.n = n;
	return f;
}

static void emit_vals(struct expand *e, char *const *v, size_t n, int dq,
                      struct flist *out) {
	if (!dq) {
		for (size_t i = 0; i < n; i++)
			fl_add(e, out, frag_make(e, v[i], strlen(v[i]), 0));
		return;
	}
	struct flist l = {0};
	for (size_t i = 0; i < n; i++)
		fl_add(e, &l, frag_make(e, v[i], strlen(v[i]), 0));
	fl_add(e, out, join(e, &l));
}

static void num_val(struct vals *v, long n) {
	snprintf(v->buf, sizeof v->buf, "%ld", n);
	v->own[0] = v->buf;
	v->v = v->own;
	v->n = 1;
	v->set = 1;
}

static int all_digits(const char *s) {
	if (!*s)
		return 0;
	for (; *s; s++)
		if (!isdigit((unsigned char)*s))
			return 0;
	return 1;
}

static void lookup(struct expand *e, const char *name, struct vals *v) {
	static char *const empty[] = {NULL};
	memset(v, 0, sizeof *v);
	v->v = empty;
	struct frame *f = e->frame;
	if (strcmp(name, "?") == 0 || strcmp(name, "status") == 0) {
		num_val(v, e->status);
	} else if (strcmp(name, "$") == 0) {
		num_val(v, e->pid);
	} else if (strcmp(name, "!") == 0) {
		if (e->last_bg)
			num_val(v, e->last_bg);
	} else if (strcmp(name, "#") == 0) {
		num_val(v, f ? (long)f->nargs : 0);
	} else if (strcmp(name, "-") == 0) {
		v->own[0] = v->buf;
		v->v = v->own;
		v->n = 1;
		v->set = 1;
	} else if (strcmp(name, "0") == 0) {
		v->own[0] = (char *)(f && f->name ? f->name : "hermit");
		v->v = v->own;
		v->n = 1;
		v->set = 1;
	} else if (strcmp(name, "@") == 0 || strcmp(name, "*") == 0 ||
	           strcmp(name, "argv") == 0) {
		v->set = 1;
		if (f) {
			v->v = f->args;
			v->n = f->nargs;
		}
	} else if (all_digits(name)) {
		unsigned long k = strtoul(name, NULL, 10);
		if (f && k >= 1 && k <= f->nargs) {
			v->v = f->args + k - 1;
			v->n = 1;
			v->set = 1;
		}
	} else {
		struct var *x = var_find(e->vars, name);
		if (x) {
			v->v = x->val.v ? x->val.v : empty;
			v->n = x->val.n;
			v->set = 1;
		}
	}
}

static int index_num(struct expand *e, const char *s, size_t n, long *out) {
	char buf[64];
	if (n == 0 || n >= sizeof buf)
		return efail(e, "bad index [%.*s]", (int)n, s);
	memcpy(buf, s, n);
	buf[n] = '\0';
	if (buf[0] == '$') {
		struct vals v;
		lookup(e, buf + 1, &v);
		if (v.n != 1)
			return efail(e, "bad index [%s]", buf);
		snprintf(buf, sizeof buf, "%s", v.v[0]);
	}
	char *end;
	long k = strtol(buf, &end, 10);
	if (*end || k == 0 || end == buf)
		return efail(e, "bad index [%s]: lists start at 1", buf);
	*out = k;
	return 0;
}

static int apply_index(struct expand *e, const char *idx, struct vals *v,
                       char ***out, size_t *n) {
	const char *dots = strstr(idx, "..");
	long a, b;
	if (dots) {
		if (index_num(e, idx, (size_t)(dots - idx), &a) < 0 ||
		    index_num(e, dots + 2, strlen(dots + 2), &b) < 0)
			return -1;
	} else {
		if (index_num(e, idx, strlen(idx), &a) < 0)
			return -1;
		b = a;
	}
	long len = (long)v->n;
	if (a < 0)
		a += len + 1;
	if (b < 0)
		b += len + 1;
	a = a < 0 ? 0 : a > len + 1 ? len + 1 : a;
	b = b < 0 ? 0 : b > len + 1 ? len + 1 : b;
	*n = 0;
	*out = arena_alloc(e->arena, (v->n + 1) * sizeof **out);
	long step = a <= b ? 1 : -1;
	for (long k = a;; k += step) {
		if (k >= 1 && k <= len)
			(*out)[(*n)++] = v->v[k - 1];
		if (k == b)
			break;
	}
	return 0;
}

static int product(struct expand *e, struct flist *acc, struct flist *l) {
	if (l->n == 1) {
		for (size_t i = 0; i < acc->n; i++)
			acc->v[i] = frag_cat(e, acc->v[i], l->v[0]);
		return 0;
	}
	if (acc->n && l->n > EXPAND_MAX / acc->n)
		return efail(e, "expansion too large");
	struct flist r = {0};
	for (size_t i = 0; i < acc->n; i++)
		for (size_t j = 0; j < l->n; j++)
			fl_add(e, &r, frag_cat(e, acc->v[i], l->v[j]));
	*acc = r;
	return 0;
}

static int word_frags(struct expand *e, struct word *w, int dq,
                      struct flist *out, int *quals) {
	struct flist acc = {0};
	if (!w || !w->parts) {
		*out = acc;
		return 0;
	}
	fl_add(e, &acc, frag_make(e, "", 0, 0));
	for (struct part *pt = w->parts; pt && acc.n; pt = pt->next) {
		struct flist l = {0};
		if (expand_part(e, pt, dq, &l, quals) < 0)
			return -1;
		if (product(e, &acc, &l) < 0)
			return -1;
	}
	*out = acc;
	return 0;
}

static char *pattern_of(struct expand *e, struct frag f) {
	char *p = arena_alloc(e->arena, f.n * 2 + 1);
	size_t k = 0;
	for (size_t i = 0; i < f.n; i++) {
		if (!f.m[i] && strchr("*?[]\\", f.s[i]))
			p[k++] = '\\';
		p[k++] = f.s[i];
	}
	p[k] = '\0';
	return p;
}

int pattern_match(const char *pat, const char *s) {
	return fnmatch(pat, s, 0) == 0;
}

static char *strip(struct expand *e, const char *s, const char *pat,
                   enum param_op op) {
	size_t n = strlen(s);
	char *tmp = arena_alloc(e->arena, n + 1);
	switch (op) {
	case PARAM_SUFFIX:
		for (size_t i = n + 1; i-- > 0;)
			if (pattern_match(pat, s + i))
				return arena_strndup(e->arena, s, i);
		break;
	case PARAM_LSUFFIX:
		for (size_t i = 0; i <= n; i++)
			if (pattern_match(pat, s + i))
				return arena_strndup(e->arena, s, i);
		break;
	case PARAM_PREFIX:
		for (size_t i = 0; i <= n; i++) {
			memcpy(tmp, s, i);
			tmp[i] = '\0';
			if (pattern_match(pat, tmp))
				return arena_strndup(e->arena, s + i, n - i);
		}
		break;
	default:
		for (size_t i = n + 1; i-- > 0;) {
			memcpy(tmp, s, i);
			tmp[i] = '\0';
			if (pattern_match(pat, tmp))
				return arena_strndup(e->arena, s + i, n - i);
		}
		break;
	}
	return arena_strndup(e->arena, s, n);
}

static size_t utf8_len(const char *s) {
	size_t n = 0;
	for (; *s; s++)
		if (((unsigned char)*s & 0xC0) != 0x80)
			n++;
	return n;
}

static int is_null(struct vals *v, int colon) {
	if (!v->set)
		return 1;
	return colon && (v->n == 0 || (v->n == 1 && v->v[0][0] == '\0'));
}

static int param(struct expand *e, struct part *pt, int dq, struct flist *out,
                 int *quals) {
	struct vals v;
	lookup(e, pt->text, &v);
	int null = is_null(&v, pt->colon);
	struct flist arg = {0};
	switch (pt->op) {
	case PARAM_PLAIN:
	case PARAM_LEN:
	case PARAM_SUFFIX:
	case PARAM_LSUFFIX:
	case PARAM_PREFIX:
	case PARAM_LPREFIX:
		if (!v.set && e->strict)
			return efail(e, "%s is not set", pt->text);
		break;
	default:
		break;
	}
	switch (pt->op) {
	case PARAM_PLAIN:
		emit_vals(e, v.v, v.n, dq, out);
		return 0;
	case PARAM_LEN: {
		struct flist l = {0};
		emit_vals(e, v.v, v.n, 1, &l);
		char buf[32];
		snprintf(buf, sizeof buf, "%zu", utf8_len(l.v[0].s));
		fl_add(e, out, frag_make(e, buf, strlen(buf), 0));
		return 0;
	}
	case PARAM_DEFAULT:
	case PARAM_ALT:
		if ((pt->op == PARAM_DEFAULT) != null) {
			if (pt->op == PARAM_DEFAULT)
				emit_vals(e, v.v, v.n, dq, out);
			else if (dq)
				fl_add(e, out, frag_make(e, "", 0, 0));
			return 0;
		}
		if (word_frags(e, pt->arg, dq, &arg, quals) < 0)
			return -1;
		if (dq)
			fl_add(e, out, join(e, &arg));
		else
			for (size_t i = 0; i < arg.n; i++)
				fl_add(e, out, arg.v[i]);
		return 0;
	case PARAM_ASSIGN: {
		if (!null) {
			emit_vals(e, v.v, v.n, dq, out);
			return 0;
		}
		if (word_frags(e, pt->arg, dq, &arg, quals) < 0)
			return -1;
		char **vals = arena_alloc(e->arena, (arg.n + 1) * sizeof *vals);
		for (size_t i = 0; i < arg.n; i++)
			vals[i] = arg.v[i].s;
		if (var_set(e->vars, pt->text, vals, arg.n, SCOPE_NEAREST) < 0)
			return efail(e, "cannot assign to %s", pt->text);
		emit_vals(e, vals, arg.n, dq, out);
		return 0;
	}
	case PARAM_ERROR:
		if (!null) {
			emit_vals(e, v.v, v.n, dq, out);
			return 0;
		}
		if (pt->arg && pt->arg->parts) {
			char *msg;
			if (expand_string(e, pt->arg, &msg) < 0)
				return -1;
			return efail(e, "%s: %s", pt->text, msg);
		}
		return efail(e, "%s is not set", pt->text);
	default: {
		if (word_frags(e, pt->arg, 0, &arg, NULL) < 0)
			return -1;
		char *pat = arg.n ? pattern_of(e, join(e, &arg)) : "";
		char **res = arena_alloc(e->arena, (v.n + 1) * sizeof *res);
		for (size_t i = 0; i < v.n; i++)
			res[i] = strip(e, v.v[i], pat, pt->op);
		emit_vals(e, res, v.n, dq, out);
		return 0;
	}
	}
}

static int command_sub(struct expand *e, struct part *pt, int dq,
                       struct flist *out) {
	char *s = NULL;
	size_t n = 0;
	e->err[0] = '\0';
	if (!e->ops || !e->ops->sub)
		return efail(e, "command substitution is not available");
	int st = e->ops->sub(e->ctx, pt->sub, &s, &n);
	if (st < 0) {
		free(s);
		return e->err[0] ? -1 : efail(e, "command substitution failed");
	}
	e->sub_status = st;
	while (n > 0 && s[n - 1] == '\n')
		n--;
	if (dq) {
		fl_add(e, out, frag_make(e, s ? s : "", n, 0));
	} else if (n > 0) {
		size_t start = 0;
		for (size_t i = 0; i <= n; i++) {
			if (i == n || s[i] == '\n') {
				fl_add(e, out, frag_make(e, s + start, i - start, 0));
				start = i + 1;
			}
		}
	}
	free(s);
	return 0;
}

static int dquote(struct expand *e, struct part *inner, struct flist *out) {
	struct flist res = {0};
	fl_add(e, &res, frag_make(e, "", 0, 0));
	int at = 0, at_empty = 0, other = 0;
	for (struct part *pt = inner; pt; pt = pt->next) {
		if (pt->kind == PART_VAR && strcmp(pt->text, "@") == 0 && !pt->index) {
			at = 1;
			struct frame *f = e->frame;
			size_t n = f ? f->nargs : 0;
			if (n == 0) {
				at_empty = 1;
				continue;
			}
			struct frag *last = &res.v[res.n - 1];
			*last = frag_cat(e, *last,
			                 frag_make(e, f->args[0], strlen(f->args[0]), 0));
			for (size_t i = 1; i < n; i++)
				fl_add(e, &res,
				       frag_make(e, f->args[i], strlen(f->args[i]), 0));
			continue;
		}
		struct flist l = {0};
		if (expand_part(e, pt, 1, &l, NULL) < 0)
			return -1;
		struct frag j = join(e, &l);
		if (j.n)
			other = 1;
		res.v[res.n - 1] = frag_cat(e, res.v[res.n - 1], j);
	}
	if (at && at_empty && !other && res.n == 1)
		return 0;
	for (size_t i = 0; i < res.n; i++) {
		memset(res.v[i].m, 0, res.v[i].n);
		fl_add(e, out, res.v[i]);
	}
	return 0;
}

static int expand_part(struct expand *e, struct part *pt, int dq,
                       struct flist *out, int *quals) {
	switch (pt->kind) {
	case PART_LIT:
		fl_add(e, out, frag_make(e, pt->text, pt->len, !pt->quoted && !dq));
		return 0;
	case PART_VAR: {
		struct vals v;
		lookup(e, pt->text, &v);
		if (!v.set && e->strict)
			return efail(e, "%s is not set", pt->text);
		char *const *vals = v.v;
		size_t n = v.n;
		if (pt->index) {
			char **sel;
			if (apply_index(e, pt->index, &v, &sel, &n) < 0)
				return -1;
			vals = sel;
		}
		emit_vals(e, vals, n, dq, out);
		return 0;
	}
	case PART_PARAM:
		return param(e, pt, dq, out, quals);
	case PART_SUB:
		return command_sub(e, pt, dq, out);
	case PART_ARITH: {
		long v;
		if (arith_text(e, pt->text, &v) < 0)
			return -1;
		char buf[32];
		snprintf(buf, sizeof buf, "%ld", v);
		fl_add(e, out, frag_make(e, buf, strlen(buf), 0));
		return 0;
	}
	case PART_TILDE: {
		const char *home = NULL;
		if (!pt->text[0]) {
			struct var *x = var_find(e->vars, "HOME");
			if (x && x->val.n)
				home = x->val.v[0];
		}
		if (!home && e->ops && e->ops->home)
			home = e->ops->home(e->ctx, pt->text[0] ? pt->text : NULL);
		if (home) {
			fl_add(e, out, frag_make(e, home, strlen(home), 0));
		} else {
			struct frag t = frag_make(e, "~", 1, 0);
			fl_add(e, out,
			       frag_cat(e, t, frag_make(e, pt->text, strlen(pt->text), 0)));
		}
		return 0;
	}
	case PART_DQ:
		return dquote(e, pt->inner, out);
	case PART_QUAL:
		if (quals)
			for (const char *q = pt->text; *q; q++)
				*quals |= *q == 'h' ? Q_HIDDEN : *q == 'f' ? Q_FILES : Q_DIRS;
		fl_add(e, out, frag_make(e, "", 0, 0));
		return 0;
	}
	return efail(e, "unknown part");
}

struct atom {
	int c;
	struct part *p;
};

struct alist {
	struct atom *v;
	size_t n;
};

struct blist {
	struct alist *v;
	size_t n, cap;
};

static void bl_add(struct expand *e, struct blist *b, struct alist a) {
	if (b->n == b->cap) {
		size_t cap = b->cap ? b->cap * 2 : 4;
		struct alist *v = arena_alloc(e->arena, cap * sizeof *v);
		if (b->n)
			memcpy(v, b->v, b->n * sizeof *v);
		b->v = v;
		b->cap = cap;
	}
	b->v[b->n++] = a;
}

static int has_brace(struct word *w) {
	for (struct part *pt = w->parts; pt; pt = pt->next)
		if (pt->kind == PART_LIT && !pt->quoted &&
		    memchr(pt->text, '{', pt->len))
			return 1;
	return 0;
}

static struct alist to_atoms(struct expand *e, struct word *w) {
	size_t n = 0;
	for (struct part *pt = w->parts; pt; pt = pt->next)
		n += pt->kind == PART_LIT && !pt->quoted ? pt->len : 1;
	struct alist a = {arena_alloc(e->arena, (n + 1) * sizeof(struct atom)), 0};
	for (struct part *pt = w->parts; pt; pt = pt->next) {
		if (pt->kind == PART_LIT && !pt->quoted) {
			for (size_t i = 0; i < pt->len; i++)
				a.v[a.n++] = (struct atom){(unsigned char)pt->text[i], NULL};
		} else {
			a.v[a.n++] = (struct atom){-1, pt};
		}
	}
	return a;
}

static int ch(struct alist *a, size_t i) { return a->v[i].p ? -1 : a->v[i].c; }

static int parse_int(const char *s, size_t n, long *out, int *pad) {
	if (n == 0 || n > 18)
		return 0;
	size_t i = s[0] == '-' ? 1 : 0;
	if (i == n)
		return 0;
	for (size_t k = i; k < n; k++)
		if (!isdigit((unsigned char)s[k]))
			return 0;
	if (s[i] == '0' && n - i > 1)
		*pad = 1;
	*out = strtol(s, NULL, 10);
	return 1;
}

static int range(struct expand *e, struct alist *a, size_t open, size_t close,
                 struct blist *alts) {
	char buf[64];
	size_t n = close - open - 1;
	if (n >= sizeof buf)
		return 0;
	for (size_t i = 0; i < n; i++) {
		int c = ch(a, open + 1 + i);
		if (c < 0)
			return 0;
		buf[i] = (char)c;
	}
	buf[n] = '\0';
	char *d1 = strstr(buf, "..");
	if (!d1)
		return 0;
	char *d2 = strstr(d1 + 2, "..");
	size_t l1 = (size_t)(d1 - buf);
	char *s2 = d1 + 2;
	size_t l2 = d2 ? (size_t)(d2 - s2) : strlen(s2);
	if (l1 == 1 && l2 == 1 && !d2 && isalpha((unsigned char)buf[0]) &&
	    isalpha((unsigned char)s2[0])) {
		int x = buf[0], y = s2[0], st = x <= y ? 1 : -1;
		for (int c = x;; c += st) {
			struct alist one = {arena_alloc(e->arena, sizeof(struct atom)), 1};
			one.v[0] = (struct atom){c, NULL};
			bl_add(e, alts, one);
			if (c == y)
				break;
		}
		return 1;
	}
	long x, y, step = 1;
	int pad = 0;
	if (!parse_int(buf, l1, &x, &pad) || !parse_int(s2, l2, &y, &pad))
		return 0;
	if (d2 && !parse_int(d2 + 2, strlen(d2 + 2), &step, &pad))
		return 0;
	if (step < 0)
		step = -step;
	if (step == 0)
		step = 1;
	int width = pad ? (int)(l1 > l2 ? l1 : l2) : 0;
	if ((x > y ? x - y : y - x) / step > EXPAND_MAX) {
		efail(e, "brace expansion too large");
		return -1;
	}
	for (long k = x; x <= y ? k <= y : k >= y; k += x <= y ? step : -step) {
		char num[32];
		int len = snprintf(num, sizeof num, "%0*ld", width, k);
		struct alist one = {arena_alloc(e->arena, len * sizeof(struct atom)),
		                    (size_t)len};
		for (int i = 0; i < len; i++)
			one.v[i] = (struct atom){(unsigned char)num[i], NULL};
		bl_add(e, alts, one);
	}
	return 1;
}

static int brace_rec(struct expand *e, struct alist a, size_t from,
                     struct blist *out, int depth) {
	if (depth > 256)
		return efail(e, "too many braces in one word");
	for (size_t i = from; i < a.n; i++) {
		if (ch(&a, i) != '{')
			continue;
		int depth = 0;
		size_t close = 0;
		struct blist alts = {0};
		size_t start = i + 1;
		int commas = 0;
		for (size_t j = i; j < a.n; j++) {
			int c = ch(&a, j);
			if (c == '{') {
				depth++;
			} else if (c == '}') {
				if (--depth == 0) {
					close = j;
					break;
				}
			} else if (c == ',' && depth == 1) {
				bl_add(e, &alts, (struct alist){a.v + start, j - start});
				start = j + 1;
				commas = 1;
			}
		}
		if (!close)
			continue;
		if (commas) {
			bl_add(e, &alts, (struct alist){a.v + start, close - start});
		} else {
			alts.n = 0;
			int r = range(e, &a, i, close, &alts);
			if (r < 0)
				return -1;
			if (!r)
				continue;
		}
		for (size_t k = 0; k < alts.n; k++) {
			size_t n = i + alts.v[k].n + (a.n - close - 1);
			struct alist b = {
			    arena_alloc(e->arena, (n + 1) * sizeof(struct atom)), n};
			memcpy(b.v, a.v, i * sizeof(struct atom));
			memcpy(b.v + i, alts.v[k].v, alts.v[k].n * sizeof(struct atom));
			memcpy(b.v + i + alts.v[k].n, a.v + close + 1,
			       (a.n - close - 1) * sizeof(struct atom));
			if (brace_rec(e, b, i, out, depth + 1) < 0)
				return -1;
			if (out->n > EXPAND_MAX)
				return efail(e, "brace expansion too large");
		}
		return 0;
	}
	bl_add(e, out, a);
	return 0;
}

static struct word *atoms_word(struct expand *e, struct alist a,
                               struct word *orig) {
	struct word *w = arena_alloc(e->arena, sizeof *w);
	w->line = orig->line;
	w->col = orig->col;
	struct part **tail = &w->parts;
	size_t i = 0;
	while (i < a.n) {
		struct part *pt = arena_alloc(e->arena, sizeof *pt);
		if (a.v[i].p) {
			*pt = *a.v[i].p;
			pt->next = NULL;
			i++;
		} else {
			size_t j = i;
			while (j < a.n && !a.v[j].p)
				j++;
			pt->kind = PART_LIT;
			pt->text = arena_alloc(e->arena, j - i + 1);
			for (size_t k = i; k < j; k++)
				pt->text[k - i] = (char)a.v[k].c;
			pt->len = j - i;
			i = j;
		}
		*tail = pt;
		tail = &pt->next;
	}
	return w;
}

struct gseg {
	char *lit, *pat;
	int glob, star2;
};

struct gent {
	char *name;
	int is_dir, is_link;
};

struct gctx {
	struct expand *e;
	struct gseg *seg;
	size_t nseg;
	int quals, dir_only;
	struct strlist res;
	struct gent *ents;
	size_t nents, capents;
};

static int seg_glob(const char *s, const char *m, size_t n) {
	for (size_t i = 0; i < n; i++) {
		if (!m[i])
			continue;
		if (s[i] == '*' || s[i] == '?')
			return 1;
		if (s[i] == '[') {
			size_t j = i + 1;
			if (j < n && (s[j] == '!' || s[j] == '^'))
				j++;
			if (j < n && s[j] == ']')
				j++;
			for (; j < n; j++)
				if (s[j] == ']' && m[j])
					return 1;
		}
	}
	return 0;
}

static int frag_glob(struct frag f) {
	size_t start = 0;
	for (size_t i = 0; i <= f.n; i++) {
		if (i == f.n || f.s[i] == '/') {
			if (seg_glob(f.s + start, f.m + start, i - start))
				return 1;
			start = i + 1;
		}
	}
	return 0;
}

static void collect(void *arg, const char *name, int is_dir, int is_link) {
	struct gctx *g = arg;
	if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
		return;
	if (g->nents == g->capents) {
		size_t cap = g->capents ? g->capents * 2 : 32;
		struct gent *v = arena_alloc(g->e->arena, cap * sizeof *v);
		if (g->nents)
			memcpy(v, g->ents, g->nents * sizeof *v);
		g->ents = v;
		g->capents = cap;
	}
	g->ents[g->nents++] = (struct gent){
	    arena_strndup(g->e->arena, name, strlen(name)), is_dir, is_link};
}

static size_t list(struct gctx *g, const char *base, struct gent **out) {
	g->nents = 0;
	g->ents = NULL;
	g->capents = 0;
	struct expand *e = g->e;
	if (e->ops && e->ops->list_dir)
		e->ops->list_dir(e->ctx, *base ? base : ".", collect, g);
	*out = g->ents;
	return g->nents;
}

static char *path_join(struct expand *e, const char *base, const char *name) {
	size_t b = strlen(base), n = strlen(name);
	char *p = arena_alloc(e->arena, b + n + 2);
	memcpy(p, base, b);
	size_t k = b;
	if (b && base[b - 1] != '/')
		p[k++] = '/';
	memcpy(p + k, name, n);
	p[k + n] = '\0';
	return p;
}

static void walk(struct gctx *g, const char *base, size_t si, int isdir,
                 int depth) {
	struct expand *e = g->e;
	if (g->res.n > EXPAND_MAX)
		return;
	if (si == g->nseg) {
		int want_dir = g->dir_only || (g->quals & Q_DIRS);
		if (want_dir || (g->quals & Q_FILES)) {
			if (isdir < 0 && e->ops->stat_path(e->ctx, base, &isdir) < 0)
				return;
			if (want_dir && !isdir)
				return;
			if ((g->quals & Q_FILES) && isdir)
				return;
		}
		if (g->dir_only) {
			sl_pushs(&g->res, path_join(e, base, ""));
		} else {
			sl_pushs(&g->res, base);
		}
		return;
	}
	struct gseg *s = &g->seg[si];
	if (!s->glob) {
		char *p = path_join(e, base, s->lit);
		int d = 0;
		if (!e->ops || !e->ops->stat_path ||
		    e->ops->stat_path(e->ctx, p, &d) < 0)
			return;
		if (si + 1 < g->nseg && !d)
			return;
		walk(g, p, si + 1, d, depth);
		return;
	}
	struct gent *ents;
	if (s->star2) {
		walk(g, base, si + 1, isdir, depth);
		if (depth >= GLOB_DEPTH)
			return;
		size_t n = list(g, base, &ents);
		for (size_t i = 0; i < n; i++) {
			if (!ents[i].is_dir || ents[i].is_link)
				continue;
			if (ents[i].name[0] == '.' && !(g->quals & Q_HIDDEN))
				continue;
			walk(g, path_join(e, base, ents[i].name), si, 1, depth + 1);
		}
		return;
	}
	size_t n = list(g, base, &ents);
	int flags = g->quals & Q_HIDDEN ? 0 : FNM_PERIOD;
	for (size_t i = 0; i < n; i++) {
		if (fnmatch(s->pat, ents[i].name, flags) != 0)
			continue;
		if (si + 1 < g->nseg && !ents[i].is_dir)
			continue;
		walk(g, path_join(e, base, ents[i].name), si + 1, ents[i].is_dir,
		     depth);
	}
}

static int cmp_str(const void *a, const void *b) {
	return strcmp(*(char *const *)a, *(char *const *)b);
}

static int glob_frag(struct expand *e, struct frag f, int quals,
                     struct strlist *out) {
	if (!e->ops || !e->ops->list_dir || !e->ops->stat_path)
		return efail(e, "patterns are not available");
	struct gctx g;
	memset(&g, 0, sizeof g);
	g.e = e;
	g.quals = quals;
	g.seg = arena_alloc(e->arena, (f.n + 1) * sizeof *g.seg);
	size_t start = 0;
	for (size_t i = 0; i <= f.n; i++) {
		if (i < f.n && f.s[i] != '/')
			continue;
		size_t len = i - start;
		if (len > 0) {
			struct gseg *s = &g.seg[g.nseg++];
			s->lit = arena_strndup(e->arena, f.s + start, len);
			struct frag sf = {f.s + start, f.m + start, len};
			s->pat = pattern_of(e, sf);
			s->glob = seg_glob(sf.s, sf.m, len);
			s->star2 =
			    len == 2 && memcmp(sf.s, "**", 2) == 0 && sf.m[0] && sf.m[1];
		} else if (i == f.n && i > 0) {
			g.dir_only = 1;
		}
		start = i + 1;
	}
	walk(&g, f.n && f.s[0] == '/' ? "/" : "", 0, -1, 0);
	if (g.res.n > EXPAND_MAX) {
		sl_free(&g.res);
		return efail(e, "too many matches for %s", f.s);
	}
	if (g.res.n == 0) {
		sl_free(&g.res);
		return efail(e, "no matches for %s", f.s);
	}
	qsort(g.res.v, g.res.n, sizeof *g.res.v, cmp_str);
	for (size_t i = 0; i < g.res.n; i++)
		sl_pushs(out, g.res.v[i]);
	sl_free(&g.res);
	return 0;
}

static int braces(struct expand *e, struct word *w, struct blist *out) {
	struct alist a = to_atoms(e, w);
	return brace_rec(e, a, 0, out, 0);
}

int expand_word(struct expand *e, struct word *w, int glob,
                struct strlist *out) {
	e->line = w->line;
	e->col = w->col;
	if (!w->parts)
		return 0;
	struct word *one[1] = {w};
	struct word **words = one;
	size_t nw = 1;
	if (has_brace(w)) {
		struct blist b = {0};
		if (braces(e, w, &b) < 0)
			return -1;
		words = arena_alloc(e->arena, (b.n + 1) * sizeof *words);
		for (size_t i = 0; i < b.n; i++)
			words[i] = atoms_word(e, b.v[i], w);
		nw = b.n;
	}
	for (size_t k = 0; k < nw; k++) {
		struct flist fl;
		int quals = 0;
		if (word_frags(e, words[k], 0, &fl, &quals) < 0)
			return -1;
		for (size_t i = 0; i < fl.n; i++) {
			if (glob && frag_glob(fl.v[i])) {
				if (glob_frag(e, fl.v[i], quals, out) < 0)
					return -1;
			} else {
				sl_push(out, fl.v[i].s, fl.v[i].n);
			}
		}
	}
	return 0;
}

int expand_words(struct expand *e, struct word *w, int glob,
                 struct strlist *out) {
	for (; w; w = w->next)
		if (expand_word(e, w, glob, out) < 0)
			return -1;
	return 0;
}

int expand_string(struct expand *e, struct word *w, char **out) {
	struct flist fl;
	if (word_frags(e, w, 1, &fl, NULL) < 0)
		return -1;
	*out = fl.n ? join(e, &fl).s : arena_strndup(e->arena, "", 0);
	return 0;
}

int expand_patterns(struct expand *e, struct word *w, struct strlist *out) {
	e->line = w->line;
	e->col = w->col;
	struct word *one[1] = {w};
	struct word **words = one;
	size_t nw = 1;
	if (has_brace(w)) {
		struct blist b = {0};
		if (braces(e, w, &b) < 0)
			return -1;
		words = arena_alloc(e->arena, (b.n + 1) * sizeof *words);
		for (size_t i = 0; i < b.n; i++)
			words[i] = atoms_word(e, b.v[i], w);
		nw = b.n;
	}
	for (size_t k = 0; k < nw; k++) {
		struct flist fl;
		if (word_frags(e, words[k], 0, &fl, NULL) < 0)
			return -1;
		for (size_t i = 0; i < fl.n; i++)
			sl_pushs(out, pattern_of(e, fl.v[i]));
	}
	return 0;
}

int arith_text(struct expand *e, const char *text, long *out) {
	struct parse_error pe;
	struct word *w = parse_text(e->arena, text, strlen(text), &pe);
	if (!w)
		return efail(e, "%s", pe.msg);
	char *s;
	if (expand_string(e, w, &s) < 0)
		return -1;
	return arith_eval(e, s, out);
}
