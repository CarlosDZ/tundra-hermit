#include <ctype.h>
#include <string.h>

#include "highlight.h"

#define HL_DEPTH 64
#define WORD_MAX 1024

enum {
	K_NONE,
	K_FOR_VAR,
	K_FOR_IN,
	K_FN_NAME,
	K_FN_PARAMS,
	K_NAME,
	K_PATTERNS,
};

struct hl {
	const char *s;
	size_t n;
	unsigned char *st;
	size_t stack[HL_DEPTH];
	char open[HL_DEPTH];
	int sp;
};

static int blank(char c) { return c == ' ' || c == '\t'; }

static int ends_word(char c) {
	return blank(c) || c == '\n' || strchr(";|&<>()", c);
}

static void paint(struct hl *h, size_t a, size_t b, int style) {
	for (size_t i = a; i < b && i < h->n; i++)
		h->st[i] = (unsigned char)style;
}

static void push(struct hl *h, size_t i, char c) {
	if (h->sp < HL_DEPTH) {
		h->stack[h->sp] = i;
		h->open[h->sp] = c;
	}
	h->sp++;
}

static int pop(struct hl *h, char c) {
	if (h->sp == 0)
		return 0;
	h->sp--;
	return h->sp >= HL_DEPTH || h->open[h->sp] == c;
}

static int name_char(char c) { return isalnum((unsigned char)c) || c == '_'; }

static size_t squote(struct hl *h, size_t i) {
	size_t j = i + 1;
	while (j < h->n && h->s[j] != '\'')
		j++;
	if (j >= h->n) {
		paint(h, i, h->n, ST_ERROR);
		return h->n;
	}
	paint(h, i, j + 1, ST_STRING);
	return j + 1;
}

static size_t dollar(struct hl *h, size_t i);

static size_t backtick(struct hl *h, size_t i) {
	size_t j = i + 1;
	while (j < h->n && h->s[j] != '`') {
		if (h->s[j] == '\\')
			j++;
		j++;
	}
	if (j >= h->n) {
		paint(h, i, h->n, ST_ERROR);
		return h->n;
	}
	paint(h, i, j + 1, ST_VAR);
	return j + 1;
}

static size_t dquote(struct hl *h, size_t i) {
	size_t j = i + 1;
	h->st[i] = ST_STRING;
	while (j < h->n && h->s[j] != '"') {
		if (h->s[j] == '\\' && j + 1 < h->n) {
			paint(h, j, j + 2, ST_STRING);
			j += 2;
		} else if (h->s[j] == '$') {
			j = dollar(h, j);
		} else if (h->s[j] == '`') {
			j = backtick(h, j);
		} else {
			h->st[j++] = ST_STRING;
		}
	}
	if (j >= h->n) {
		paint(h, i, h->n, ST_ERROR);
		return h->n;
	}
	h->st[j] = ST_STRING;
	return j + 1;
}

static size_t dollar(struct hl *h, size_t i) {
	const char *s = h->s;
	size_t n = h->n, j = i + 1;
	if (j < n && (s[j] == '(' || s[j] == '{')) {
		char o = s[j], c = o == '(' ? ')' : '}';
		int depth = 0;
		size_t k = j;
		for (; k < n; k++) {
			if (s[k] == '\\') {
				k++;
			} else if (s[k] == '\'') {
				while (k + 1 < n && s[k + 1] != '\'')
					k++;
				k++;
			} else if (s[k] == o) {
				depth++;
			} else if (s[k] == c && --depth == 0) {
				break;
			}
		}
		if (k >= n) {
			paint(h, i, n, ST_ERROR);
			return n;
		}
		paint(h, i, k + 1, ST_VAR);
		return k + 1;
	}
	if (j < n && name_char(s[j]) && !isdigit((unsigned char)s[j])) {
		while (j < n && name_char(s[j]))
			j++;
	} else if (j < n && strchr("@*#?$!-0123456789", s[j])) {
		j++;
	} else {
		return j;
	}
	if (j < n && s[j] == '[') {
		size_t k = j;
		while (k < n && s[k] != ']' && !ends_word(s[k]))
			k++;
		if (k < n && s[k] == ']')
			j = k + 1;
	}
	paint(h, i, j, ST_VAR);
	return j;
}

static size_t word(struct hl *h, size_t i, char *lit, int *plain) {
	const char *s = h->s;
	size_t k = 0;
	*plain = 1;
	while (i < h->n && !ends_word(s[i])) {
		char c = s[i];
		if (c == '\\') {
			*plain = 0;
			i += i + 1 < h->n ? 2 : 1;
		} else if (c == '\'') {
			*plain = 0;
			i = squote(h, i);
		} else if (c == '"') {
			*plain = 0;
			i = dquote(h, i);
		} else if (c == '`') {
			*plain = 0;
			i = backtick(h, i);
		} else if (c == '$') {
			*plain = 0;
			i = dollar(h, i);
		} else {
			if (k + 1 < WORD_MAX)
				lit[k++] = c;
			else
				*plain = 0;
			i++;
		}
	}
	lit[k] = '\0';
	return i;
}

static int keyword(const char *w) {
	static const char *const kws[] = {"if",   "else", "for", "while", "switch",
	                                  "case", "fn",   "let", "export"};
	for (size_t i = 0; i < sizeof kws / sizeof kws[0]; i++)
		if (strcmp(w, kws[i]) == 0)
			return 1;
	return 0;
}

static int is_name(const char *w) {
	if (!*w || isdigit((unsigned char)*w))
		return 0;
	for (; *w; w++)
		if (!name_char(*w))
			return 0;
	return 1;
}

static size_t to_block(struct hl *h, size_t i) {
	while (i < h->n &&
	       !(h->s[i] == '{' &&
	         (i + 1 >= h->n || blank(h->s[i + 1]) || h->s[i + 1] == '\n')))
		i++;
	return i;
}

void highlight(const char *s, size_t n, const struct hl_env *env,
               unsigned char *st) {
	memset(st, ST_PLAIN, n);
	struct hl h = {s, n, st, {0}, {0}, 0};
	int expect = 1, kw = K_NONE, redir = 0, closed = 0;
	char lit[WORD_MAX];
	size_t i = 0;
	while (i < n) {
		char c = s[i];
		if (blank(c)) {
			i++;
			continue;
		}
		if (c == '\\' && i + 1 < n && s[i + 1] == '\n') {
			i += 2;
			continue;
		}
		if (c == '\n' || c == ';') {
			if (c == ';')
				st[i] = ST_OP;
			i++;
			expect = 1;
			kw = K_NONE;
			redir = closed = 0;
			continue;
		}
		if (c == '#') {
			size_t j = i;
			while (j < n && s[j] != '\n')
				j++;
			paint(&h, i, j, ST_COMMENT);
			i = j;
			continue;
		}
		if (c == '|' || c == '&') {
			size_t j = i + 1;
			if (c == '&' && j < n && s[j] == '>') {
				j++;
				if (j < n && s[j] == '>')
					j++;
				paint(&h, i, j, ST_OP);
				i = j;
				redir = 1;
				continue;
			}
			if (j < n && s[j] == c)
				j++;
			else if (c == '&' && n - j >= 6 && !memcmp(s + j, "detach", 6))
				j += 6;
			paint(&h, i, j, ST_OP);
			i = j;
			expect = 1;
			kw = K_NONE;
			closed = 0;
			continue;
		}
		if (c == '>' || c == '<') {
			size_t j = i + 1;
			while (j < n && j < i + 3 && (s[j] == '>' || s[j] == '<'))
				j++;
			if (j < n && s[j] == '&') {
				j++;
				while (j < n && (isdigit((unsigned char)s[j]) || s[j] == '-'))
					j++;
				paint(&h, i, j, ST_OP);
				i = j;
				continue;
			}
			if (j < n && s[j] == '-' && s[j - 1] == '<')
				j++;
			paint(&h, i, j, ST_OP);
			i = j;
			redir = 1;
			continue;
		}
		if (c == '(' || c == ')') {
			if (c == '(')
				push(&h, i, '(');
			st[i] = c == '(' || pop(&h, '(') ? ST_OP : ST_ERROR;
			i++;
			expect = c == '(';
			continue;
		}
		if (c == '{' && (i + 1 >= n || blank(s[i + 1]) || s[i + 1] == '\n')) {
			push(&h, i, '{');
			st[i++] = ST_OP;
			expect = 1;
			kw = K_NONE;
			closed = 0;
			continue;
		}
		if (c == '}' &&
		    (i + 1 >= n || ends_word(s[i + 1]) || s[i + 1] == '}')) {
			st[i] = pop(&h, '{') ? ST_OP : ST_ERROR;
			i++;
			expect = 0;
			closed = 1;
			continue;
		}
		if (isdigit((unsigned char)c)) {
			size_t j = i;
			while (j < n && isdigit((unsigned char)s[j]))
				j++;
			if (j < n && (s[j] == '>' || s[j] == '<')) {
				paint(&h, i, j, ST_OP);
				i = j;
				continue;
			}
		}
		if (n - i >= 4 &&
		    (!memcmp(s + i, "err>", 4) || !memcmp(s + i, "out>", 4))) {
			size_t j = i + 4;
			if (n - j >= 3 &&
			    (!memcmp(s + j, "out", 3) || !memcmp(s + j, "err", 3)) &&
			    (j + 3 == n || ends_word(s[j + 3]))) {
				paint(&h, i, j + 3, ST_OP);
				i = j + 3;
				continue;
			}
			paint(&h, i, i + 3, ST_OP);
			i += 3;
			continue;
		}
		size_t start = i;
		int plain;
		i = word(&h, i, lit, &plain);
		if (redir) {
			redir = 0;
			continue;
		}
		if (closed) {
			closed = 0;
			if (plain && strcmp(lit, "else") == 0) {
				paint(&h, start, i, ST_KEYWORD);
				expect = 1;
			}
			continue;
		}
		if (kw == K_FOR_VAR) {
			paint(&h, start, i, ST_VAR);
			kw = K_FOR_IN;
			continue;
		}
		if (kw == K_FOR_IN) {
			kw = K_NONE;
			if (plain && strcmp(lit, "in") == 0) {
				paint(&h, start, i, ST_KEYWORD);
			} else {
				i = to_block(&h, i);
			}
			continue;
		}
		if (kw == K_FN_NAME || kw == K_FN_PARAMS || kw == K_NAME) {
			paint(&h, start, i, kw == K_FN_NAME ? ST_CMD : ST_VAR);
			kw = kw == K_FN_NAME ? K_FN_PARAMS : kw == K_NAME ? K_NONE : kw;
			continue;
		}
		if (kw == K_PATTERNS)
			continue;
		if (expect) {
			if (plain && keyword(lit)) {
				paint(&h, start, i, ST_KEYWORD);
				expect = !strcmp(lit, "if") || !strcmp(lit, "while") ||
				         !strcmp(lit, "else");
				kw = !strcmp(lit, "for")      ? K_FOR_VAR
				     : !strcmp(lit, "fn")     ? K_FN_NAME
				     : !strcmp(lit, "switch") ? K_PATTERNS
				     : !strcmp(lit, "case")   ? K_PATTERNS
				     : expect                 ? K_NONE
				                              : K_NAME;
				continue;
			}
			if (plain && strcmp(lit, "!") == 0) {
				paint(&h, start, i, ST_OP);
				continue;
			}
			size_t k = start;
			while (k < i && name_char(s[k]))
				k++;
			if (k > start && k < i && s[k] == '=' &&
			    !isdigit((unsigned char)s[start])) {
				paint(&h, start, k, ST_VAR);
				st[k] = ST_OP;
				continue;
			}
			if (plain && is_name(lit)) {
				size_t j = i;
				while (j < n && blank(s[j]))
					j++;
				if (j < n && s[j] == '=' &&
				    (j + 1 >= n || blank(s[j + 1]) || s[j + 1] == '\n')) {
					paint(&h, start, i, ST_VAR);
					st[j] = ST_OP;
					i = j + 1;
					expect = 0;
					continue;
				}
			}
			expect = 0;
			if (!plain) {
				for (size_t q = start; q < i; q++)
					if (st[q] == ST_PLAIN)
						st[q] = ST_CMD;
				continue;
			}
			int fn = i + 1 < n && s[i] == '(' && s[i + 1] == ')';
			int ok = fn || !env || !env->command || env->command(env->ctx, lit);
			paint(&h, start, i, ok ? ST_CMD : ST_ERROR);
			continue;
		}
		if (plain && strpbrk(lit, "*?[") && env && env->glob &&
		    !env->glob(env->ctx, lit))
			paint(&h, start, i, ST_ERROR);
	}
	for (int k = 0; k < h.sp && k < HL_DEPTH; k++)
		st[h.stack[k]] = ST_ERROR;
}
