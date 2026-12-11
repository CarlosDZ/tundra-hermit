#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "arena.h"
#include "edit.h"
#include "history.h"

#define COUNT_MAX 9999
#define UNDO_MAX 200

static const char *tx(const struct edit *e) { return e->buf.s ? e->buf.s : ""; }

static size_t nextc(const struct edit *e, size_t i) {
	const char *s = tx(e);
	size_t n = e->buf.n;
	if (i >= n)
		return n;
	i++;
	while (i < n && ((unsigned char)s[i] & 0xC0) == 0x80)
		i++;
	return i;
}

static size_t prevc(const struct edit *e, size_t i) {
	const char *s = tx(e);
	if (i == 0)
		return 0;
	i--;
	while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80)
		i--;
	return i;
}

static uint32_t cpat(const struct edit *e, size_t i) {
	if (i >= e->buf.n)
		return 0;
	uint32_t cp;
	if (utf8_decode(tx(e) + i, e->buf.n - i, &cp) == 0)
		return 0xFFFD;
	return cp;
}

static size_t lstart(const struct edit *e, size_t i) {
	const char *s = tx(e);
	while (i > 0 && s[i - 1] != '\n')
		i--;
	return i;
}

static size_t lend(const struct edit *e, size_t i) {
	const char *s = tx(e);
	while (i < e->buf.n && s[i] != '\n')
		i++;
	return i;
}

static size_t lastc(const struct edit *e, size_t i) {
	size_t a = lstart(e, i), b = lend(e, i);
	return b > a ? prevc(e, b) : a;
}

static size_t firstnb(const struct edit *e, size_t i) {
	size_t j = lstart(e, i), b = lend(e, i);
	while (j < b && (tx(e)[j] == ' ' || tx(e)[j] == '\t'))
		j++;
	return j < b ? j : (b > lstart(e, i) ? prevc(e, b) : j);
}

static void clamp(struct edit *e) {
	if (e->cur > e->buf.n)
		e->cur = e->buf.n;
	if (e->mode != EDIT_INSERT && e->cur > lastc(e, e->cur))
		e->cur = lastc(e, e->cur);
}

static int cls(uint32_t c, int big) {
	if (c == 0 || c == ' ' || c == '\t' || c == '\n')
		return 0;
	if (big || c >= 0x80 || isalnum((int)c) || c == '_')
		return 1;
	return 2;
}

static long col_of(const struct edit *e, size_t i) {
	long c = 0;
	for (size_t j = lstart(e, i); j < i; j = nextc(e, j))
		c++;
	return c;
}

static size_t at_col(const struct edit *e, size_t ls, long col) {
	size_t j = ls, b = lend(e, ls);
	while (col-- > 0 && j < b)
		j = nextc(e, j);
	return j;
}

static void del(struct edit *e, size_t a, size_t b) {
	if (b <= a)
		return;
	memmove(e->buf.s + a, e->buf.s + b, e->buf.n - b + 1);
	e->buf.n -= b - a;
}

static void ins(struct edit *e, size_t at, const char *s, size_t n) {
	if (n == 0)
		return;
	size_t old = e->buf.n;
	ob_addn(&e->buf, s, n);
	memmove(e->buf.s + at + n, e->buf.s + at, old - at);
	memcpy(e->buf.s + at, s, n);
	e->buf.s[e->buf.n] = '\0';
}

static void snap_free(struct edit_snap *s) {
	while (s) {
		struct edit_snap *next = s->next;
		free(s->text);
		free(s);
		s = next;
	}
}

static struct edit_snap *snap_new(const struct edit *e) {
	struct edit_snap *s = xmalloc(sizeof *s);
	s->text = xmalloc(e->buf.n + 1);
	memcpy(s->text, tx(e), e->buf.n);
	s->text[e->buf.n] = '\0';
	s->len = e->buf.n;
	s->cur = e->cur;
	s->next = NULL;
	return s;
}

static void snap(struct edit *e) {
	struct edit_snap *s = snap_new(e);
	s->next = e->undo;
	e->undo = s;
	snap_free(e->redo);
	e->redo = NULL;
	if (++e->nundo > UNDO_MAX) {
		struct edit_snap *k = e->undo;
		for (int i = 1; i < UNDO_MAX && k->next; i++)
			k = k->next;
		snap_free(k->next);
		k->next = NULL;
		e->nundo = UNDO_MAX;
	}
}

static void restore(struct edit *e, struct edit_snap *s) {
	e->buf.n = 0;
	ob_addn(&e->buf, s->text, s->len);
	e->cur = s->cur;
}

static void undo(struct edit *e, int redo) {
	struct edit_snap **from = redo ? &e->redo : &e->undo;
	struct edit_snap **to = redo ? &e->undo : &e->redo;
	struct edit_snap *s = *from;
	if (!s)
		return;
	*from = s->next;
	struct edit_snap *cur = snap_new(e);
	cur->next = *to;
	*to = cur;
	restore(e, s);
	s->next = NULL;
	snap_free(s);
	if (!redo)
		e->nundo--;
	clamp(e);
}

void edit_init(struct edit *e) {
	memset(e, 0, sizeof *e);
	ob_adds(&e->buf, "");
	e->hpos = -1;
	e->want_col = -1;
}

void edit_free(struct edit *e) {
	ob_free(&e->buf);
	ob_free(&e->reg);
	ob_free(&e->draft);
	ob_free(&e->query);
	ob_free(&e->saved);
	cands_free(&e->cands);
	snap_free(e->undo);
	snap_free(e->redo);
	memset(e, 0, sizeof *e);
}

static void reset_pending(struct edit *e) {
	e->count = e->opcount = 0;
	e->op = e->leader = e->pend = e->obj = 0;
}

void edit_reset(struct edit *e) {
	e->buf.n = 0;
	e->buf.s[0] = '\0';
	e->cur = 0;
	e->mode = EDIT_INSERT;
	reset_pending(e);
	snap_free(e->undo);
	snap_free(e->redo);
	e->undo = e->redo = NULL;
	e->nundo = 0;
	e->snapped = 0;
	e->hpos = -1;
	e->want_col = -1;
	e->help[0] = '\0';
	e->ph = 0;
	e->searching = 0;
	e->nmatch = 0;
	e->menu = 0;
	cands_clear(&e->cands);
}

void edit_set(struct edit *e, const char *s, size_t n) {
	e->buf.n = 0;
	ob_addn(&e->buf, s, n);
	e->cur = e->buf.n;
	clamp(e);
}

static int mark_char(char c) {
	return isalnum((unsigned char)c) || c == '_' || c == '-';
}

static size_t mark_len(const char *s, size_t n) {
	if (n < 3 || s[0] != '<')
		return 0;
	size_t i = 1;
	while (i < n && mark_char(s[i]))
		i++;
	return i > 1 && i < n && s[i] == '>' ? i + 1 : 0;
}

int edit_mark(const char *s, size_t n, size_t *a, size_t *b) {
	int sq = 0, dq = 0;
	for (size_t i = 0; i < n; i++) {
		char c = s[i];
		if (sq) {
			if (c == '\'' && i + 1 < n && s[i + 1] == '\'')
				i++;
			else if (c == '\'')
				sq = 0;
		} else if (c == '\\') {
			i++;
		} else if (dq) {
			dq = c != '"';
		} else if (c == '\'') {
			sq = 1;
		} else if (c == '"') {
			dq = 1;
		} else if (mark_len(s + i, n - i)) {
			*a = i;
			*b = i + mark_len(s + i, n - i);
			return 1;
		}
	}
	return 0;
}

void edit_replace(struct edit *e, size_t a, size_t b, const char *s, size_t n) {
	snap(e);
	e->snapped = 0;
	del(e, a, b);
	ins(e, a, s, n);
	e->mode = EDIT_INSERT;
	e->menu = 0;
	e->cur = a + n;
	size_t ma, mb;
	e->ph = edit_mark(s, n, &ma, &mb);
	if (e->ph) {
		e->ph_a = e->cur = a + ma;
		e->ph_b = a + mb;
	}
}

int edit_selection(const struct edit *e, size_t *a, size_t *b) {
	if (e->mode != EDIT_VISUAL && e->mode != EDIT_VLINE)
		return 0;
	size_t lo = e->anchor < e->cur ? e->anchor : e->cur;
	size_t hi = e->anchor < e->cur ? e->cur : e->anchor;
	if (e->mode == EDIT_VLINE) {
		*a = lstart(e, lo);
		*b = lend(e, hi);
	} else {
		*a = lo;
		*b = nextc(e, hi);
		if (*b > lend(e, hi) && hi < e->buf.n)
			*b = lend(e, hi);
	}
	return 1;
}

static void insert_text(struct edit *e, const char *s, size_t n) {
	if (!e->snapped) {
		snap(e);
		e->snapped = 1;
	}
	ins(e, e->cur, s, n);
	e->cur += n;
}

static void insert_paste(struct edit *e, const char *s, size_t n) {
	struct obuf b = {0};
	for (size_t i = 0; i < n; i++) {
		if (s[i] == '\r') {
			ob_add(&b, '\n');
			if (i + 1 < n && s[i + 1] == '\n')
				i++;
		} else {
			ob_add(&b, s[i]);
		}
	}
	if (b.n)
		insert_text(e, b.s, b.n);
	ob_free(&b);
}

static size_t word_fwd(const struct edit *e, size_t i, int big) {
	size_t n = e->buf.n;
	if (i >= n)
		return n;
	int c0 = cls(cpat(e, i), big);
	if (c0)
		while (i < n && cls(cpat(e, i), big) == c0)
			i = nextc(e, i);
	while (i < n && cls(cpat(e, i), big) == 0)
		i = nextc(e, i);
	return i;
}

static size_t word_back(const struct edit *e, size_t i, int big) {
	if (i == 0)
		return 0;
	i = prevc(e, i);
	while (i > 0 && cls(cpat(e, i), big) == 0)
		i = prevc(e, i);
	int c = cls(cpat(e, i), big);
	while (c && i > 0 && cls(cpat(e, prevc(e, i)), big) == c)
		i = prevc(e, i);
	return i;
}

static size_t word_end(const struct edit *e, size_t i, int big) {
	size_t n = e->buf.n;
	if (i >= n)
		return i;
	size_t j = nextc(e, i);
	while (j < n && cls(cpat(e, j), big) == 0)
		j = nextc(e, j);
	if (j >= n)
		return i;
	int c = cls(cpat(e, j), big);
	while (nextc(e, j) < n && cls(cpat(e, nextc(e, j)), big) == c)
		j = nextc(e, j);
	return j;
}

static int find_on_line(const struct edit *e, int kind, uint32_t ch,
                        unsigned cnt, size_t *out) {
	size_t i = e->cur, ls = lstart(e, i), le = lend(e, i);
	int fwd = kind == 'f' || kind == 't';
	size_t found = i;
	for (unsigned k = 0; k < cnt; k++) {
		size_t j = found;
		int hit = 0;
		if (fwd) {
			j = nextc(e, j);
			if (kind == 't' && k == 0 && j < le && cpat(e, j) == ch)
				j = nextc(e, j);
			for (; j < le; j = nextc(e, j))
				if (cpat(e, j) == ch) {
					hit = 1;
					break;
				}
		} else {
			if (kind == 'T' && k == 0 && j > ls && cpat(e, prevc(e, j)) == ch)
				j = prevc(e, j);
			while (j > ls) {
				j = prevc(e, j);
				if (cpat(e, j) == ch) {
					hit = 1;
					break;
				}
			}
		}
		if (!hit)
			return 0;
		found = j;
	}
	if (kind == 't')
		found = prevc(e, found);
	else if (kind == 'T')
		found = nextc(e, found);
	*out = found;
	return 1;
}

static int match_bracket(const struct edit *e, size_t *out) {
	static const char pairs[] = "(){}[]";
	size_t i = e->cur, le = lend(e, i);
	const char *s = tx(e);
	while (i < le && !strchr(pairs, s[i]))
		i++;
	if (i >= le)
		return 0;
	const char *p = strchr(pairs, s[i]);
	int k = (int)(p - pairs);
	char open = pairs[k & ~1], close = pairs[k | 1];
	int depth = 0;
	if (k % 2 == 0) {
		for (size_t j = i; j < e->buf.n; j++) {
			depth += s[j] == open ? 1 : s[j] == close ? -1 : 0;
			if (depth == 0) {
				*out = j;
				return 1;
			}
		}
	} else {
		for (size_t j = i + 1; j-- > 0;) {
			depth += s[j] == close ? 1 : s[j] == open ? -1 : 0;
			if (depth == 0) {
				*out = j;
				return 1;
			}
		}
	}
	return 0;
}

struct mres {
	size_t to;
	int incl;
	int lines;
};

static int vertical(const struct edit *e, int down, unsigned cnt, size_t *out) {
	size_t i = e->cur;
	long col = e->want_col >= 0 ? e->want_col : col_of(e, i);
	for (unsigned k = 0; k < cnt; k++) {
		if (down) {
			size_t le = lend(e, i);
			if (le >= e->buf.n)
				return 0;
			i = le + 1;
		} else {
			size_t ls = lstart(e, i);
			if (ls == 0)
				return 0;
			i = lstart(e, ls - 1);
		}
	}
	*out = at_col(e, lstart(e, i), col);
	return 1;
}

static int motion(struct edit *e, uint32_t c, unsigned cnt, int op,
                  struct mres *m) {
	size_t i = e->cur;
	memset(m, 0, sizeof *m);
	m->to = i;
	switch (c) {
	case 'h':
		for (unsigned k = 0; k < cnt && m->to > lstart(e, i); k++)
			m->to = prevc(e, m->to);
		return 1;
	case 'l': {
		size_t limit = op ? lend(e, i) : lastc(e, i);
		for (unsigned k = 0; k < cnt && m->to < limit; k++)
			m->to = nextc(e, m->to);
		if (m->to > limit)
			m->to = limit;
		return 1;
	}
	case '0':
		m->to = lstart(e, i);
		return 1;
	case '^':
	case 'H':
		m->to = firstnb(e, i);
		return 1;
	case '$':
	case 'L':
		m->to = lastc(e, i);
		m->incl = lend(e, i) > lstart(e, i);
		return 1;
	case 'w':
	case 'W': {
		int big = c == 'W';
		for (unsigned k = 0; k < cnt; k++)
			m->to = word_fwd(e, m->to, big);
		if (op && m->to > lend(e, i))
			m->to = lend(e, i);
		if (op && m->to == lend(e, i) && lend(e, i) < e->buf.n && m->to == i)
			return 0;
		return 1;
	}
	case 'b':
	case 'B':
		for (unsigned k = 0; k < cnt; k++)
			m->to = word_back(e, m->to, c == 'B');
		return 1;
	case 'e':
	case 'E':
		for (unsigned k = 0; k < cnt; k++)
			m->to = word_end(e, m->to, c == 'E');
		m->incl = 1;
		return 1;
	case '%':
		m->incl = 1;
		return match_bracket(e, &m->to) ? 1 : -1;
	case 'G':
		m->to = lstart(e, e->buf.n);
		m->lines = 1;
		return 1;
	case 'j':
	case 'k':
		m->lines = 1;
		return vertical(e, c == 'j', cnt, &m->to) ? 1 : -1;
	case ';':
	case ',': {
		if (!e->find)
			return -1;
		int kind = e->find;
		if (c == ',')
			kind = kind == 'f'   ? 'F'
			       : kind == 'F' ? 'f'
			       : kind == 't' ? 'T'
			                     : 't';
		m->incl = kind == 'f' || kind == 't';
		return find_on_line(e, kind, e->find_ch, cnt, &m->to) ? 1 : -1;
	}
	}
	return 0;
}

static int text_object(const struct edit *e, int around, uint32_t c, size_t *a,
                       size_t *b) {
	size_t i = e->cur, ls = lstart(e, i), le = lend(e, i);
	const char *s = tx(e);
	if (c == 'w' || c == 'W') {
		int big = c == 'W';
		int k = cls(cpat(e, i), big);
		size_t x = i, y = i;
		while (x > ls && cls(cpat(e, prevc(e, x)), big) == k)
			x = prevc(e, x);
		while (y < le && cls(cpat(e, y), big) == k)
			y = nextc(e, y);
		if (around) {
			size_t z = y;
			while (z < le && cls(cpat(e, z), big) == 0)
				z = nextc(e, z);
			if (k != 0 && z == y) {
				while (x > ls && cls(cpat(e, prevc(e, x)), big) == 0)
					x = prevc(e, x);
			} else if (k == 0) {
				int k2 = cls(cpat(e, z), big);
				while (z < le && cls(cpat(e, z), big) == k2)
					z = nextc(e, z);
			}
			y = z;
		}
		*a = x;
		*b = y;
		return y > x;
	}
	if (c == '"' || c == '\'' || c == '`') {
		size_t q[64];
		int nq = 0;
		for (size_t j = ls; j < le && nq < 64; j++)
			if (s[j] == (char)c && (j == ls || s[j - 1] != '\\'))
				q[nq++] = j;
		for (int k = 0; k + 1 < nq; k += 2) {
			if (i <= q[k + 1]) {
				*a = around ? q[k] : q[k] + 1;
				*b = around ? q[k + 1] + 1 : q[k + 1];
				return 1;
			}
		}
		return 0;
	}
	const char *open = "({[<", *close = ")}]>";
	const char *p = strchr("({[<b", (int)c), *pc = strchr(")}]>B", (int)c);
	int k;
	if (p && *p)
		k = c == 'b' ? 0 : (int)(p - "({[<b");
	else if (pc && *pc)
		k = c == 'B' ? 1 : (int)(pc - ")}]>B");
	else
		return 0;
	char o = open[k], cl = close[k];
	int depth = 0;
	size_t start = 0;
	int found = 0;
	for (size_t j = i + 1; j-- > 0;) {
		if (s[j] == cl && j != i)
			depth++;
		else if (s[j] == o) {
			if (depth == 0) {
				start = j;
				found = 1;
				break;
			}
			depth--;
		}
	}
	if (!found)
		return 0;
	depth = 0;
	for (size_t j = start + 1; j < e->buf.n; j++) {
		if (s[j] == o) {
			depth++;
		} else if (s[j] == cl) {
			if (depth == 0) {
				*a = around ? start : start + 1;
				*b = around ? j + 1 : j;
				return 1;
			}
			depth--;
		}
	}
	return 0;
}

static void set_reg(struct edit *e, size_t a, size_t b, int lines) {
	e->reg.n = 0;
	ob_addn(&e->reg, tx(e) + a, b - a);
	if (lines && e->reg.n && e->reg.s[e->reg.n - 1] == '\n')
		e->reg.s[--e->reg.n] = '\0';
	e->reg_lines = lines;
}

static void enter_insert(struct edit *e) {
	e->mode = EDIT_INSERT;
	e->want_col = -1;
}

static void apply_range(struct edit *e, int op, size_t a, size_t b) {
	if (b < a)
		b = a;
	switch (op) {
	case 'y':
		set_reg(e, a, b, 0);
		if (a < e->cur)
			e->cur = a;
		break;
	case 'x':
	case 'd':
	case 'c':
		snap(e);
		if (op == 'x')
			set_reg(e, a, b, 0);
		del(e, a, b);
		e->cur = a;
		if (op == 'c') {
			e->snapped = 1;
			enter_insert(e);
		}
		break;
	}
	if (e->mode != EDIT_INSERT)
		e->mode = EDIT_NORMAL;
	clamp(e);
}

static void apply_lines(struct edit *e, int op, size_t p, size_t q) {
	if (q < p) {
		size_t t = p;
		p = q;
		q = t;
	}
	size_t a = lstart(e, p), b = lend(e, q);
	if (e->mode != EDIT_INSERT)
		e->mode = EDIT_NORMAL;
	if (op == 'y') {
		set_reg(e, a, b, 1);
		if (lstart(e, e->cur) != a)
			e->cur = firstnb(e, a);
		clamp(e);
		return;
	}
	snap(e);
	if (op == 'x')
		set_reg(e, a, b, 1);
	if (op == 'c') {
		del(e, a, b);
		e->cur = a;
		e->snapped = 1;
		enter_insert(e);
		return;
	}
	size_t da = a, db = b;
	if (db < e->buf.n)
		db++;
	else if (da > 0)
		da--;
	del(e, da, db);
	e->cur = da < e->buf.n ? firstnb(e, da == a ? da : lstart(e, da)) : 0;
	if (da != a)
		e->cur = firstnb(e, lstart(e, da > 0 ? da - 1 : 0));
	if (e->buf.n == 0)
		e->cur = 0;
	clamp(e);
}

static void paste(struct edit *e, int before, unsigned cnt) {
	if (!e->reg.n && !e->reg_lines)
		return;
	snap(e);
	struct obuf t = {0};
	for (unsigned k = 0; k < cnt; k++) {
		if (k && e->reg_lines)
			ob_add(&t, '\n');
		ob_addn(&t, e->reg.s ? e->reg.s : "", e->reg.n);
	}
	if (e->reg_lines) {
		if (before) {
			size_t at = lstart(e, e->cur);
			ob_add(&t, '\n');
			ins(e, at, t.s, t.n);
			e->cur = at;
		} else {
			size_t at = lend(e, e->cur);
			ins(e, at, "\n", 1);
			ins(e, at + 1, t.s, t.n);
			e->cur = at + 1;
		}
	} else {
		size_t at = e->cur;
		if (!before && lend(e, at) > lstart(e, at))
			at = nextc(e, at);
		ins(e, at, t.s, t.n);
		e->cur = prevc(e, at + t.n);
	}
	ob_free(&t);
	clamp(e);
}

static void toggle_case(struct edit *e, size_t a, size_t b, int how) {
	struct obuf t = {0};
	for (size_t j = a; j < b; j = nextc(e, j)) {
		uint32_t c = cpat(e, j);
		uint32_t m = how == 'u'            ? (uint32_t)towlower((wint_t)c)
		             : how == 'U'          ? (uint32_t)towupper((wint_t)c)
		             : iswupper((wint_t)c) ? (uint32_t)towlower((wint_t)c)
		                                   : (uint32_t)towupper((wint_t)c);
		char buf[4];
		ob_addn(&t, buf, utf8_encode(m, buf));
	}
	del(e, a, b);
	ins(e, a, t.s ? t.s : "", t.n);
	ob_free(&t);
}

static void hist_go(struct edit *e, const struct edit_env *env, int dir) {
	if (!env || env->nhist == 0)
		return;
	if (e->hpos < 0) {
		if (dir > 0)
			return;
		e->draft.n = 0;
		ob_addn(&e->draft, tx(e), e->buf.n);
		e->hpos = (long)env->nhist - 1;
	} else if (dir < 0) {
		if (e->hpos == 0)
			return;
		e->hpos--;
	} else if (e->hpos == (long)env->nhist - 1) {
		e->hpos = -1;
		edit_set(e, e->draft.s ? e->draft.s : "", e->draft.n);
		return;
	} else {
		e->hpos++;
	}
	const char *h = env->hist[e->hpos];
	e->buf.n = 0;
	ob_adds(&e->buf, h);
	e->cur = dir < 0 ? e->buf.n : lend(e, 0);
	e->want_col = -1;
	e->snapped = 0;
	clamp(e);
}

static void up_down(struct edit *e, const struct edit_env *env, int down) {
	size_t to;
	if (vertical(e, down, 1, &to)) {
		if (e->want_col < 0)
			e->want_col = col_of(e, e->cur);
		e->cur = to;
		clamp(e);
		return;
	}
	hist_go(e, env, down ? 1 : -1);
}

static int is_complete(const struct edit *e, const struct edit_env *env) {
	return !env || !env->complete || env->complete(env->ctx, tx(e), e->buf.n);
}

static size_t help_end(const char *s, size_t i, size_t n) {
	int sq = 0, dq = 0;
	for (; i < n; i++) {
		char c = s[i];
		if (sq) {
			if (c == '\'' && i + 1 < n && s[i + 1] == '\'')
				i++;
			else if (c == '\'')
				sq = 0;
		} else if (c == '\\') {
			i++;
		} else if (dq) {
			dq = c != '"';
		} else if (c == '\'') {
			sq = 1;
		} else if (c == '"') {
			dq = 1;
		} else if (strchr(";|&(){}\n>", c) ||
		           (c == '<' && !mark_len(s + i, n - i))) {
			break;
		} else if (c == '<') {
			i += mark_len(s + i, n - i) - 1;
		}
	}
	if (i > n)
		i = n;
	while (i > 0 && (s[i - 1] == ' ' || s[i - 1] == '\t'))
		i--;
	return i;
}

static int help_word(struct edit *e) {
	const char *s = tx(e);
	size_t i = e->cur;
	while (i > 0 && !strchr(";|&({}\n", s[i - 1]))
		i--;
	for (;;) {
		while (i < e->buf.n && (s[i] == ' ' || s[i] == '\t'))
			i++;
		size_t j = i;
		while (j < e->buf.n && !strchr(" \t\n;|&(){}<>", s[j]))
			j++;
		if (j == i)
			return 0;
		size_t n = j - i;
		const char *eq = memchr(s + i, '=', n);
		int kw = (n == 2 && !memcmp(s + i, "if", 2)) ||
		         (n == 5 && !memcmp(s + i, "while", 5)) ||
		         (n == 4 && !memcmp(s + i, "else", 4)) ||
		         (n == 1 && s[i] == '!');
		if (kw || (eq && eq > s + i)) {
			i = j;
			continue;
		}
		const char *q = strpbrk(s + i, "'\"$`\\");
		if (n >= sizeof e->help || (q && q < s + j))
			return 0;
		memcpy(e->help, s + i, n);
		e->help[n] = '\0';
		e->help_a = i;
		e->help_b = help_end(s, j, e->buf.n);
		return 1;
	}
}

static struct hist_lists lists_of(const struct edit_env *env) {
	struct hist_lists l = {0};
	if (env) {
		l.session = env->hist;
		l.nsession = env->nhist;
		l.all = env->all;
		l.nall = env->nall;
	}
	return l;
}

void edit_search_update(struct edit *e, const struct edit_env *env) {
	struct hist_lists l = lists_of(env);
	e->nmatch =
	    hist_search(&l, e->query.s ? e->query.s : "", e->matches, EDIT_MATCHES);
	if (e->sel >= e->nmatch)
		e->sel = e->nmatch ? e->nmatch - 1 : 0;
}

const char *edit_hint(const struct edit *e, const struct edit_env *env) {
	if (e->searching || e->mode != EDIT_INSERT || e->cur != e->buf.n ||
	    e->buf.n == 0)
		return NULL;
	struct hist_lists l = lists_of(env);
	return hist_hint(&l, tx(e), e->buf.n);
}

static int search_begin(struct edit *e, const struct edit_env *env) {
	e->saved.n = 0;
	ob_addn(&e->saved, tx(e), e->buf.n);
	e->saved_cur = e->cur;
	e->saved_mode = e->mode;
	e->query.n = 0;
	for (size_t i = 0; i < e->buf.n; i++)
		ob_add(&e->query, tx(e)[i] == '\n' ? ' ' : tx(e)[i]);
	ob_add(&e->query, '\0');
	e->query.n--;
	e->searching = 1;
	e->sel = 0;
	reset_pending(e);
	edit_search_update(e, env);
	return EDIT_SEARCH;
}

static void search_end(struct edit *e, int take) {
	e->searching = 0;
	if (take && e->nmatch) {
		snap(e);
		edit_set(e, e->matches[e->sel], strlen(e->matches[e->sel]));
		e->mode = EDIT_INSERT;
		e->cur = e->buf.n;
	} else {
		edit_set(e, e->saved.s ? e->saved.s : "", e->saved.n);
		e->mode = e->saved_mode;
		e->cur = e->saved_cur;
		clamp(e);
	}
	e->snapped = 0;
	e->hpos = -1;
	e->want_col = -1;
	e->nmatch = 0;
}

static void query_add(struct edit *e, const char *s, size_t n) {
	for (size_t i = 0; i < n; i++)
		ob_add(&e->query, s[i] == '\n' || s[i] == '\r' ? ' ' : s[i]);
}

static int search_key(struct edit *e, const struct key *k,
                      const struct edit_env *env) {
	uint32_t c = k->code;
	unsigned mods = k->mods & ~MOD_SHIFT;
	if (mods == MOD_CTRL) {
		if (c == 'c' || c == 'g') {
			search_end(e, 0);
		} else if (c == 'j' || c == 'n' || c == 'r') {
			if (e->sel + 1 < e->nmatch)
				e->sel++;
		} else if (c == 'k' || c == 'p') {
			if (e->sel > 0)
				e->sel--;
		} else if (c == 'w' || c == 'u') {
			size_t n = e->query.n;
			while (c == 'w' && n > 0 && e->query.s[n - 1] == ' ')
				n--;
			while (n > 0 && (c == 'u' || e->query.s[n - 1] != ' '))
				n--;
			e->query.n = n;
			if (e->query.s)
				e->query.s[n] = '\0';
			e->sel = 0;
			edit_search_update(e, env);
		}
		return EDIT_NONE;
	}
	switch (c) {
	case KEY_ESC:
		search_end(e, 0);
		return EDIT_NONE;
	case KEY_ENTER:
	case KEY_TAB:
		search_end(e, 1);
		return EDIT_NONE;
	case KEY_DOWN:
		if (e->sel + 1 < e->nmatch)
			e->sel++;
		return EDIT_NONE;
	case KEY_UP:
		if (e->sel > 0)
			e->sel--;
		return EDIT_NONE;
	case KEY_BACKSPACE:
		if (e->query.n > 0) {
			size_t n = e->query.n - 1;
			while (n > 0 && ((unsigned char)e->query.s[n] & 0xC0) == 0x80)
				n--;
			e->query.n = n;
			e->query.s[n] = '\0';
		}
		e->sel = 0;
		edit_search_update(e, env);
		return EDIT_NONE;
	case KEY_PASTE:
		query_add(e, k->text, k->len);
		e->sel = 0;
		edit_search_update(e, env);
		return EDIT_NONE;
	}
	if (c >= 0x20 && c < KEY_ENTER && c != 0x7f && !mods) {
		char buf[4];
		query_add(e, buf, utf8_encode(c, buf));
		e->sel = 0;
		edit_search_update(e, env);
	}
	return EDIT_NONE;
}

static int quoted_at(const struct edit *e, size_t pos) {
	const char *s = tx(e);
	char q = 0;
	for (size_t i = 0; i < pos; i++) {
		if (q == '\'') {
			if (s[i] == '\'')
				q = 0;
		} else if (s[i] == '\\') {
			i++;
		} else if (q == '"') {
			if (s[i] == '"')
				q = 0;
		} else if (s[i] == '\'' || s[i] == '"') {
			q = s[i];
		}
	}
	return q != 0;
}

static int word_sep(char c) {
	return c == ' ' || c == '\t' || c == '\n' || strchr(";|&(){}", c);
}

static int bang_range(struct edit *e, size_t a, size_t b,
                      const struct edit_env *env) {
	if (b - a < 2 || tx(e)[a] != '!' || quoted_at(e, a))
		return 0;
	struct hist_lists l = lists_of(env);
	struct obuf out = {0};
	int ok = hist_bang(&l, tx(e) + a, b - a, &out);
	if (ok) {
		if (!e->snapped) {
			snap(e);
			e->snapped = e->mode == EDIT_INSERT;
		}
		del(e, a, b);
		ins(e, a, out.s ? out.s : "", out.n);
		if (e->cur >= b)
			e->cur = e->cur - (b - a) + out.n;
		else if (e->cur > a)
			e->cur = a + out.n;
	}
	ob_free(&out);
	return ok;
}

static int bang_before_cursor(struct edit *e, const struct edit_env *env) {
	size_t a = e->cur;
	while (a > 0 && !word_sep(tx(e)[a - 1]))
		a--;
	return bang_range(e, a, e->cur, env);
}

static int bang_all(struct edit *e, const struct edit_env *env) {
	int done = 0;
	size_t i = 0;
	while (i < e->buf.n) {
		while (i < e->buf.n && word_sep(tx(e)[i]))
			i++;
		size_t a = i;
		while (i < e->buf.n && !word_sep(tx(e)[i]))
			i++;
		size_t before = e->buf.n;
		if (bang_range(e, a, i, env)) {
			done++;
			i = i + e->buf.n - before;
		}
	}
	return done;
}

static int abbr_before_cursor(struct edit *e, const struct edit_env *env) {
	size_t start;
	if (!env || !env->abbr || !comp_command_word(tx(e), e->cur, &start))
		return 0;
	char *w = xmalloc(e->cur - start + 1);
	memcpy(w, tx(e) + start, e->cur - start);
	w[e->cur - start] = '\0';
	const char *v = env->abbr(env->actx, w);
	free(w);
	if (!v)
		return 0;
	if (!e->snapped) {
		snap(e);
		e->snapped = e->mode == EDIT_INSERT;
	}
	size_t n = strlen(v);
	del(e, start, e->cur);
	ins(e, start, v, n);
	e->cur = start + n;
	return 1;
}

static void take_hint(struct edit *e, const struct edit_env *env, int word) {
	const char *h = edit_hint(e, env);
	if (!h)
		return;
	size_t n = strlen(h);
	if (word) {
		size_t i = 0;
		while (i < n && (h[i] == ' ' || h[i] == '\t'))
			i++;
		while (i < n && h[i] != ' ' && h[i] != '\t' && h[i] != '\n')
			i++;
		n = i;
	}
	struct obuf t = {0};
	ob_addn(&t, h, n);
	insert_text(e, t.s, t.n);
	ob_free(&t);
}

static void menu_apply(struct edit *e, size_t i) {
	struct cand *c = &e->cands.v[i];
	struct obuf t = {0};
	if (c->raw)
		ob_adds(&t, c->text);
	else
		comp_escape(c->text, &t);
	if (!c->dir && (e->cur >= e->buf.n || tx(e)[e->cur] != ' '))
		ob_add(&t, ' ');
	if (!e->snapped) {
		snap(e);
		e->snapped = 1;
	}
	del(e, e->wstart, e->cur);
	ins(e, e->wstart, t.s, t.n);
	e->cur = e->wstart + t.n;
	ob_free(&t);
	e->menu = 0;
	cands_clear(&e->cands);
}

static size_t gather(struct edit *e, const struct edit_env *env) {
	cands_clear(&e->cands);
	if (!env || !env->candidates)
		return 0;
	size_t start = e->cur;
	size_t n = env->candidates(env->cctx, tx(e), e->cur, &e->cands, &start);
	e->wstart = start <= e->cur ? start : e->cur;
	return n;
}

static void complete_tab(struct edit *e, const struct edit_env *env, int menu) {
	size_t n = gather(e, env);
	e->menu = 0;
	e->msel = 0;
	if (n == 0)
		return;
	if (n == 1 && !menu) {
		menu_apply(e, 0);
		return;
	}
	size_t common = comp_common(&e->cands);
	struct obuf word = {0};
	comp_word(tx(e), e->wstart, e->cur, &word);
	if (!menu && common > word.n) {
		struct obuf t = {0}, pre = {0};
		ob_addn(&pre, e->cands.v[0].text, common);
		if (e->cands.v[0].raw)
			ob_adds(&t, pre.s);
		else
			comp_escape(pre.s, &t);
		if (!e->snapped) {
			snap(e);
			e->snapped = 1;
		}
		del(e, e->wstart, e->cur);
		ins(e, e->wstart, t.s, t.n);
		e->cur = e->wstart + t.n;
		ob_free(&t);
		ob_free(&pre);
	}
	e->menu = 1;
	ob_free(&word);
}

static int menu_key(struct edit *e, const struct key *k) {
	uint32_t c = k->code;
	unsigned mods = k->mods & ~MOD_SHIFT;
	size_t n = e->cands.n;
	if (!e->menu || n == 0) {
		e->menu = 0;
		return 0;
	}
	if ((mods == MOD_CTRL && (c == 'j' || c == 'n')) ||
	    (!mods && c == KEY_DOWN)) {
		e->msel = (e->msel + 1) % n;
		return 1;
	}
	if ((mods == MOD_CTRL && (c == 'k' || c == 'p')) ||
	    (!mods && c == KEY_UP)) {
		e->msel = e->msel ? e->msel - 1 : n - 1;
		return 1;
	}
	if (!mods && (c == KEY_TAB || c == KEY_ENTER)) {
		menu_apply(e, e->msel);
		return 1;
	}
	if (c == KEY_ESC) {
		e->menu = 0;
		cands_clear(&e->cands);
		return 1;
	}
	e->menu = 0;
	cands_clear(&e->cands);
	return 0;
}

static int insert_key(struct edit *e, const struct key *k,
                      const struct edit_env *env) {
	uint32_t c = k->code;
	unsigned mods = k->mods & ~MOD_SHIFT;
	int was_menu = e->menu;
	if (menu_key(e, k))
		return EDIT_NONE;
	if (c == KEY_TAB && !mods) {
		complete_tab(e, env, 0);
		return EDIT_NONE;
	}
	if (c == ' ' && mods == MOD_CTRL) {
		complete_tab(e, env, 1);
		return EDIT_NONE;
	}
	if (was_menu && ((c >= 0x20 && c < KEY_ENTER && c != ' ' && !mods) ||
	                 (c == KEY_BACKSPACE && !mods))) {
		int r = insert_key(e, k, env);
		if (gather(e, env))
			e->menu = 1;
		return r;
	}
	if (c == KEY_PASTE) {
		insert_paste(e, k->text, k->len);
		return EDIT_NONE;
	}
	if (mods == MOD_ALT && c == 'l') {
		take_hint(e, env, 1);
		return EDIT_NONE;
	}
	if (mods == MOD_CTRL) {
		if (c == 'c')
			return EDIT_CANCEL;
		if (c == 'd')
			return e->buf.n == 0 ? EDIT_EOF : EDIT_NONE;
		if (c == 'r')
			return search_begin(e, env);
		if (c == 'l') {
			take_hint(e, env, 0);
			return EDIT_NONE;
		}
		if (c == 'w' || c == 'u') {
			size_t a = c == 'w' ? word_back(e, e->cur, 0) : lstart(e, e->cur);
			if (c == 'w' && a < lstart(e, e->cur))
				a = e->cur > lstart(e, e->cur) ? lstart(e, e->cur)
				                               : prevc(e, e->cur);
			if (a < e->cur) {
				if (!e->snapped) {
					snap(e);
					e->snapped = 1;
				}
				del(e, a, e->cur);
				e->cur = a;
			}
		}
		if (c != KEY_LEFT && c != KEY_RIGHT && c != KEY_BACKSPACE)
			return EDIT_NONE;
	}
	switch (c) {
	case KEY_ENTER:
		if (!(k->mods & (MOD_ALT | MOD_SHIFT))) {
			if (bang_all(e, env) || abbr_before_cursor(e, env))
				return EDIT_NONE;
			if (is_complete(e, env))
				return EDIT_ACCEPT;
		}
		insert_text(e, "\n", 1);
		return EDIT_NONE;
	case KEY_ESC:
		e->mode = EDIT_NORMAL;
		if (e->cur > lstart(e, e->cur))
			e->cur = prevc(e, e->cur);
		e->snapped = 0;
		e->want_col = -1;
		clamp(e);
		return EDIT_NONE;
	case KEY_BACKSPACE:
		if (mods & (MOD_CTRL | MOD_ALT)) {
			size_t a = word_back(e, e->cur, 0);
			if (a < e->cur) {
				insert_text(e, "", 0);
				del(e, a, e->cur);
				e->cur = a;
			}
		} else if (e->cur > 0) {
			insert_text(e, "", 0);
			size_t a = prevc(e, e->cur);
			del(e, a, e->cur);
			e->cur = a;
		}
		return EDIT_NONE;
	case KEY_DELETE:
		if (e->cur < e->buf.n) {
			insert_text(e, "", 0);
			del(e, e->cur, nextc(e, e->cur));
		}
		return EDIT_NONE;
	case KEY_LEFT:
		e->cur = mods & MOD_CTRL ? word_back(e, e->cur, 0) : prevc(e, e->cur);
		e->want_col = -1;
		return EDIT_NONE;
	case KEY_RIGHT:
		if (!mods && e->cur == e->buf.n && edit_hint(e, env)) {
			take_hint(e, env, 0);
			return EDIT_NONE;
		}
		e->cur = mods & MOD_CTRL ? word_fwd(e, e->cur, 0) : nextc(e, e->cur);
		e->want_col = -1;
		return EDIT_NONE;
	case KEY_HOME:
		e->cur = lstart(e, e->cur);
		e->want_col = -1;
		return EDIT_NONE;
	case KEY_END:
		if (!mods && e->cur == e->buf.n && edit_hint(e, env)) {
			take_hint(e, env, 0);
			return EDIT_NONE;
		}
		e->cur = lend(e, e->cur);
		e->want_col = -1;
		return EDIT_NONE;
	case KEY_UP:
	case KEY_DOWN:
		up_down(e, env, c == KEY_DOWN);
		return EDIT_NONE;
	}
	if (c >= 0x20 && c < KEY_ENTER && c != 0x7f && !mods) {
		if (c == ' ' && !bang_before_cursor(e, env))
			abbr_before_cursor(e, env);
		char buf[4];
		insert_text(e, buf, utf8_encode(c, buf));
		e->want_col = -1;
	}
	return EDIT_NONE;
}

static void visual_op(struct edit *e, int op) {
	size_t a, b;
	edit_selection(e, &a, &b);
	int lines = e->mode == EDIT_VLINE;
	e->mode = EDIT_NORMAL;
	if (lines && (op == 'd' || op == 'x' || op == 'c' || op == 'y')) {
		apply_lines(e, op, a, b > a ? b - 1 : a);
		return;
	}
	switch (op) {
	case 'y':
	case 'd':
	case 'x':
	case 'c':
		apply_range(e, op, a, b);
		return;
	case 'p': {
		snap(e);
		del(e, a, b);
		ins(e, a, e->reg.s ? e->reg.s : "", e->reg.n);
		e->cur = e->reg.n ? prevc(e, a + e->reg.n) : a;
		break;
	}
	case '~':
	case 'u':
	case 'U':
		snap(e);
		toggle_case(e, a, b, op);
		e->cur = a;
		break;
	}
	clamp(e);
}

static int pending_char(struct edit *e, uint32_t c) {
	int pend = e->pend;
	e->pend = 0;
	if (c >= KEY_ENTER || c < 0x20)
		return 0;
	if (pend == 'r') {
		unsigned cnt = e->count ? e->count : 1;
		size_t j = e->cur, le = lend(e, j);
		for (unsigned k = 0; k < cnt; k++) {
			if (j >= le)
				return 0;
			j = nextc(e, j);
		}
		snap(e);
		struct obuf t = {0};
		char buf[4];
		for (unsigned k = 0; k < cnt; k++)
			ob_addn(&t, buf, utf8_encode(c, buf));
		del(e, e->cur, j);
		ins(e, e->cur, t.s, t.n);
		e->cur = prevc(e, e->cur + t.n);
		ob_free(&t);
		return 0;
	}
	if (pend == 'g') {
		if (c != 'g')
			return 0;
		return 'g';
	}
	e->find = pend;
	e->find_ch = c;
	return ';';
}

static void after_motion(struct edit *e, struct mres *m, int moved_vertical) {
	if (!moved_vertical)
		e->want_col = -1;
	e->cur = m->to;
	clamp(e);
}

static int run_motion(struct edit *e, uint32_t c, const struct edit_env *env) {
	unsigned cnt = e->count ? e->count : 1;
	unsigned total = cnt * (e->opcount ? e->opcount : 1);
	struct mres m;
	int op = e->op;
	if (c == 'g') {
		memset(&m, 0, sizeof m);
		m.to = 0;
		m.lines = 1;
	} else {
		if (op == 'c' && (c == 'w' || c == 'W') &&
		    cls(cpat(e, e->cur), c == 'W')) {
			c = c == 'w' ? 'e' : 'E';
			size_t to = e->cur;
			if (word_end(e, to, c == 'E') == to ||
			    cls(cpat(e, nextc(e, to)), c == 'E') !=
			        cls(cpat(e, to), c == 'E'))
				total--;
			for (unsigned k = 0; k < total; k++)
				to = word_end(e, to, c == 'E');
			memset(&m, 0, sizeof m);
			m.to = to;
			m.incl = 1;
			goto have;
		}
		int r = motion(e, c, total, op != 0 || e->mode >= EDIT_VISUAL, &m);
		if (r == 0)
			return 0;
		if (r < 0) {
			if (!op && (c == 'j' || c == 'k') && e->mode == EDIT_NORMAL)
				hist_go(e, env, c == 'j' ? 1 : -1);
			reset_pending(e);
			return 1;
		}
		if (e->mode >= EDIT_VISUAL && m.to > lastc(e, m.to) && c != '$')
			m.to = lastc(e, m.to);
	}
have:
	if (!op) {
		if (c == 'j' || c == 'k') {
			if (e->want_col < 0)
				e->want_col = col_of(e, e->cur);
			e->cur = m.to;
			clamp(e);
		} else {
			after_motion(e, &m, 0);
		}
		reset_pending(e);
		return 1;
	}
	size_t a = e->cur < m.to ? e->cur : m.to;
	size_t b = e->cur < m.to ? m.to : e->cur;
	reset_pending(e);
	if (m.lines) {
		apply_lines(e, op, a, b);
		return 1;
	}
	if (m.incl)
		b = nextc(e, b);
	apply_range(e, op, a, b);
	return 1;
}

static int normal_key(struct edit *e, const struct key *k,
                      const struct edit_env *env) {
	uint32_t c = k->code;
	unsigned mods = k->mods & ~MOD_SHIFT;
	if (mods == MOD_CTRL) {
		if (c == 'c')
			return EDIT_CANCEL;
		if (c == 'r' && !e->op)
			undo(e, 1);
		reset_pending(e);
		return EDIT_NONE;
	}
	if (mods)
		return EDIT_NONE;
	if (c == KEY_PASTE) {
		enter_insert(e);
		insert_paste(e, k->text, k->len);
		return EDIT_NONE;
	}
	switch (c) {
	case KEY_LEFT:
	case KEY_BACKSPACE:
		c = 'h';
		break;
	case KEY_RIGHT:
		c = 'l';
		break;
	case KEY_UP:
		c = 'k';
		break;
	case KEY_DOWN:
		c = 'j';
		break;
	case KEY_HOME:
		c = '0';
		break;
	case KEY_END:
		c = '$';
		break;
	case KEY_DELETE:
		c = 'x';
		break;
	case KEY_ESC:
		reset_pending(e);
		if (e->mode >= EDIT_VISUAL)
			e->mode = EDIT_NORMAL;
		clamp(e);
		return EDIT_NONE;
	case KEY_ENTER:
		reset_pending(e);
		if (e->mode >= EDIT_VISUAL)
			e->mode = EDIT_NORMAL;
		if (bang_all(e, env)) {
			clamp(e);
			return EDIT_NONE;
		}
		return is_complete(e, env) ? EDIT_ACCEPT : EDIT_NONE;
	}
	if (c >= KEY_ENTER)
		return EDIT_NONE;
	if (e->obj) {
		int around = e->obj == 'a';
		e->obj = 0;
		size_t a, b;
		if (!text_object(e, around, c, &a, &b)) {
			reset_pending(e);
			return EDIT_NONE;
		}
		if (e->mode >= EDIT_VISUAL) {
			e->anchor = a;
			e->cur = b > a ? prevc(e, b) : a;
			return EDIT_NONE;
		}
		int op = e->op;
		reset_pending(e);
		apply_range(e, op, a, b);
		return EDIT_NONE;
	}
	if (e->pend) {
		int m = pending_char(e, c);
		if (m)
			run_motion(e, (uint32_t)m, env);
		else
			reset_pending(e);
		return EDIT_NONE;
	}
	if (e->leader) {
		e->leader = 0;
		if (c != 'x') {
			reset_pending(e);
			return EDIT_NONE;
		}
		if (e->mode >= EDIT_VISUAL) {
			visual_op(e, 'x');
			return EDIT_NONE;
		}
		e->opcount = e->count;
		e->count = 0;
		e->op = 'x';
		return EDIT_NONE;
	}
	if ((c >= '1' && c <= '9') || (c == '0' && e->count)) {
		e->count = e->count * 10 + (c - '0');
		if (e->count > COUNT_MAX)
			e->count = COUNT_MAX;
		return EDIT_NONE;
	}
	if (c == ' ') {
		e->leader = 1;
		return EDIT_NONE;
	}
	if (strchr("fFtTr", (int)c) && c) {
		e->pend = (int)c;
		return EDIT_NONE;
	}
	if (c == 'g') {
		e->pend = 'g';
		return EDIT_NONE;
	}
	if ((c == 'i' || c == 'a') && (e->op || e->mode >= EDIT_VISUAL)) {
		e->obj = (int)c;
		return EDIT_NONE;
	}
	if (e->op) {
		int dbl = (e->op == 'x' && c == 'x') || (c == (uint32_t)e->op);
		if (dbl) {
			unsigned cnt =
			    (e->count ? e->count : 1) * (e->opcount ? e->opcount : 1);
			size_t b = e->cur;
			for (unsigned j = 1; j < cnt && lend(e, b) < e->buf.n; j++)
				b = lend(e, b) + 1;
			int op = e->op;
			reset_pending(e);
			apply_lines(e, op, e->cur, b);
			return EDIT_NONE;
		}
		if (!run_motion(e, c, env))
			reset_pending(e);
		return EDIT_NONE;
	}
	if (e->mode >= EDIT_VISUAL) {
		switch (c) {
		case 'v':
		case 'V':
			if ((c == 'v') == (e->mode == EDIT_VISUAL))
				e->mode = EDIT_NORMAL;
			else
				e->mode = c == 'v' ? EDIT_VISUAL : EDIT_VLINE;
			reset_pending(e);
			clamp(e);
			return EDIT_NONE;
		case 'o': {
			size_t t = e->anchor;
			e->anchor = e->cur;
			e->cur = t;
			return EDIT_NONE;
		}
		case 'd':
		case 'x':
		case 'X':
		case 'D':
			visual_op(e, 'd');
			reset_pending(e);
			return EDIT_NONE;
		case 'y':
		case 'Y':
		case 'c':
		case 's':
		case 'p':
		case 'P':
		case '~':
		case 'u':
		case 'U':
			visual_op(e, c == 'Y'   ? 'y'
			             : c == 's' ? 'c'
			             : c == 'P' ? 'p'
			                        : (int)c);
			reset_pending(e);
			return EDIT_NONE;
		}
		run_motion(e, c, env);
		return EDIT_NONE;
	}
	unsigned cnt = e->count ? e->count : 1;
	switch (c) {
	case 'd':
	case 'c':
	case 'y':
		e->op = (int)c;
		e->opcount = e->count;
		e->count = 0;
		return EDIT_NONE;
	case 'x':
	case 'X': {
		size_t a = e->cur, b = e->cur;
		if (c == 'x') {
			size_t le = lend(e, a);
			for (unsigned j = 0; j < cnt && b < le; j++)
				b = nextc(e, b);
		} else {
			size_t ls = lstart(e, a);
			for (unsigned j = 0; j < cnt && a > ls; j++)
				a = prevc(e, a);
		}
		reset_pending(e);
		if (b > a)
			apply_range(e, 'd', a, b);
		return EDIT_NONE;
	}
	case 'D':
	case 'C':
	case 'Y': {
		size_t le = lend(e, e->cur);
		reset_pending(e);
		apply_range(e, c == 'D' ? 'd' : c == 'C' ? 'c' : 'y', e->cur, le);
		return EDIT_NONE;
	}
	case 's': {
		size_t b = e->cur, le = lend(e, b);
		for (unsigned j = 0; j < cnt && b < le; j++)
			b = nextc(e, b);
		reset_pending(e);
		apply_range(e, 'c', e->cur, b);
		return EDIT_NONE;
	}
	case 'S':
		reset_pending(e);
		apply_lines(e, 'c', e->cur, e->cur);
		return EDIT_NONE;
	case 'i':
	case 'a':
	case 'I':
	case 'A':
		reset_pending(e);
		if (c == 'a' && lend(e, e->cur) > lstart(e, e->cur))
			e->cur = nextc(e, e->cur);
		else if (c == 'I')
			e->cur = firstnb(e, e->cur);
		else if (c == 'A')
			e->cur = lend(e, e->cur);
		e->snapped = 0;
		enter_insert(e);
		return EDIT_NONE;
	case 'o':
	case 'O': {
		reset_pending(e);
		snap(e);
		e->snapped = 1;
		size_t at = c == 'o' ? lend(e, e->cur) : lstart(e, e->cur);
		ins(e, at, "\n", 1);
		e->cur = c == 'o' ? at + 1 : at;
		enter_insert(e);
		return EDIT_NONE;
	}
	case 'p':
	case 'P':
		reset_pending(e);
		paste(e, c == 'P', cnt);
		return EDIT_NONE;
	case 'u':
		reset_pending(e);
		for (unsigned j = 0; j < cnt; j++)
			undo(e, 0);
		return EDIT_NONE;
	case '~': {
		size_t b = e->cur, le = lend(e, b);
		for (unsigned j = 0; j < cnt && b < le; j++)
			b = nextc(e, b);
		reset_pending(e);
		if (b > e->cur) {
			snap(e);
			toggle_case(e, e->cur, b, '~');
			e->cur = b;
			clamp(e);
		}
		return EDIT_NONE;
	}
	case 'v':
	case 'V':
		reset_pending(e);
		e->anchor = e->cur;
		e->mode = c == 'v' ? EDIT_VISUAL : EDIT_VLINE;
		return EDIT_NONE;
	case '?':
		reset_pending(e);
		return help_word(e) ? EDIT_HELP : EDIT_NONE;
	case '/':
		return search_begin(e, env);
	}
	if (!run_motion(e, c, env))
		reset_pending(e);
	return EDIT_NONE;
}

static int ph_key(const struct edit *e, const struct key *k) {
	unsigned mods = k->mods & ~MOD_SHIFT;
	return !e->searching && e->mode == EDIT_INSERT && !e->menu &&
	       e->cur == e->ph_a && e->ph_b <= e->buf.n &&
	       (k->code == KEY_PASTE ||
	        (k->code >= 0x20 && k->code < KEY_ENTER && !mods));
}

int edit_key(struct edit *e, const struct key *k, const struct edit_env *env) {
	if (k->code == KEY_NONE || k->code == KEY_UNKNOWN)
		return EDIT_NONE;
	if (e->ph && ph_key(e, k)) {
		snap(e);
		e->snapped = 1;
		del(e, e->ph_a, e->ph_b);
	}
	e->ph = 0;
	int r = e->searching             ? search_key(e, k, env)
	        : e->mode == EDIT_INSERT ? insert_key(e, k, env)
	                                 : normal_key(e, k, env);
	if (e->cur > e->buf.n)
		e->cur = e->buf.n;
	return r;
}
