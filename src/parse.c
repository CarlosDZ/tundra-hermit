#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "parse.h"

#define DEPTH_MAX 200
#define TOKBUF 4

enum tok {
	T_EOF,
	T_NEWLINE,
	T_WORD,
	T_SEMI,
	T_AMP,
	T_DETACH,
	T_AND,
	T_OR,
	T_PIPE,
	T_LPAREN,
	T_RPAREN,
	T_LBRACE,
	T_RBRACE,
	T_REDIR,
};

struct token {
	enum tok kind;
	int line, col;
	size_t off, end;
	struct word *word;
	struct redir *redir;
};

struct pend {
	struct redir *r;
	struct pend *next;
};

struct pctx {
	struct arena *arena;
	struct parse_error *err;
	int failed;
	int depth;
};

struct ps {
	struct pctx *cx;
	const char *src;
	size_t len, pos;
	int line, col;
	struct token buf[TOKBUF];
	int nbuf;
	size_t last_end;
	struct pend *pend, **pend_tail;
};

struct sbuf {
	char *s;
	size_t len, cap;
};

struct wb {
	struct ps *p;
	struct part *head, **tail;
	struct sbuf lit;
	int has_lit, lit_quoted;
	int any;
	int has_glob;
	int assign;
	size_t nchars;
	int last_char, last_unq;
};

static struct node *parse_list(struct ps *p, enum tok stop);
static struct node *parse_and_or(struct ps *p);
static void lex_dollar(struct ps *p, struct wb *w, int dq);
static void lex_backtick(struct ps *p, struct wb *w, int dq);
static void lex_squote(struct ps *p, struct wb *w);
static void lex_dquote(struct ps *p, struct wb *w);

static void fail(struct ps *p, int line, int col, int incomplete,
                 const char *fmt, ...) {
	if (p->cx->failed)
		return;
	p->cx->failed = 1;
	struct parse_error *e = p->cx->err;
	e->line = line;
	e->col = col;
	e->incomplete = incomplete;
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(e->msg, sizeof e->msg, fmt, ap);
	va_end(ap);
}

static int failed(struct ps *p) { return p->cx->failed; }

static int peekc(struct ps *p) {
	return p->pos < p->len ? (unsigned char)p->src[p->pos] : -1;
}

static int peekat(struct ps *p, size_t k) {
	return p->pos + k < p->len ? (unsigned char)p->src[p->pos + k] : -1;
}

static void adv(struct ps *p) {
	if (p->pos >= p->len)
		return;
	if (p->src[p->pos] == '\n') {
		p->line++;
		p->col = 1;
	} else {
		p->col++;
	}
	p->pos++;
}

static void advn(struct ps *p, size_t n) {
	while (n--)
		adv(p);
}

static void *alloc(struct ps *p, size_t n) {
	return arena_alloc(p->cx->arena, n);
}

static void sb_add(struct sbuf *b, char c) {
	if (b->len + 1 >= b->cap) {
		size_t cap = b->cap ? b->cap * 2 : 64;
		char *s = realloc(b->s, cap);
		if (!s)
			arena_oom();
		b->s = s;
		b->cap = cap;
	}
	b->s[b->len++] = c;
	b->s[b->len] = '\0';
}

static void sb_free(struct sbuf *b) {
	free(b->s);
	b->s = NULL;
	b->len = b->cap = 0;
}

static int is_blank(int c) { return c == ' ' || c == '\t'; }

static int is_delim(int c) {
	return c < 0 || c == ' ' || c == '\t' || c == '\n' || c == ';' ||
	       c == '&' || c == '|' || c == '(' || c == ')' || c == '<' || c == '>';
}

static int is_name_start(int c) { return isalpha(c) || c == '_'; }

static int is_name_char(int c) { return isalnum(c) || c == '_'; }

static int is_name(const char *s) {
	if (!is_name_start((unsigned char)*s))
		return 0;
	while (*++s)
		if (!is_name_char((unsigned char)*s))
			return 0;
	return 1;
}

static void wb_init(struct wb *w, struct ps *p) {
	memset(w, 0, sizeof *w);
	w->p = p;
	w->tail = &w->head;
}

static void wb_append(struct wb *w, struct part *pt) {
	*w->tail = pt;
	w->tail = &pt->next;
}

static void wb_flush(struct wb *w) {
	if (!w->has_lit)
		return;
	struct part *pt = alloc(w->p, sizeof *pt);
	pt->kind = PART_LIT;
	pt->text =
	    arena_strndup(w->p->cx->arena, w->lit.s ? w->lit.s : "", w->lit.len);
	pt->len = w->lit.len;
	pt->quoted = w->lit_quoted;
	wb_append(w, pt);
	w->lit.len = 0;
	w->has_lit = 0;
}

static void wb_char(struct wb *w, int c, int quoted) {
	if (w->has_lit && w->lit.len == 0)
		w->has_lit = 0;
	if (w->has_lit && w->lit_quoted != quoted)
		wb_flush(w);
	w->has_lit = 1;
	w->lit_quoted = quoted;
	sb_add(&w->lit, (char)c);
	w->any = 1;
	if (!quoted && (c == '*' || c == '?' || c == '['))
		w->has_glob = 1;
	if (w->assign == 0) {
		if (!quoted && c == '=' && w->nchars > 0)
			w->assign = 1;
		else if (quoted || !(w->nchars ? is_name_char(c) : is_name_start(c)))
			w->assign = -1;
	}
	w->nchars++;
	w->last_char = c;
	w->last_unq = !quoted;
}

static void wb_quoted_empty(struct wb *w) {
	if (!w->has_lit || !w->lit_quoted) {
		wb_flush(w);
		w->has_lit = 1;
		w->lit_quoted = 1;
	}
	w->any = 1;
	if (w->assign == 0)
		w->assign = -1;
}

static void wb_part(struct wb *w, struct part *pt) {
	if (w->has_lit && w->lit.len == 0)
		w->has_lit = 0;
	wb_flush(w);
	wb_append(w, pt);
	w->any = 1;
	if (w->assign == 0)
		w->assign = -1;
	w->nchars++;
	w->last_unq = 0;
}

static struct word *wb_word(struct wb *w, int line, int col) {
	wb_flush(w);
	sb_free(&w->lit);
	struct word *wd = alloc(w->p, sizeof *wd);
	wd->parts = w->head;
	wd->line = line;
	wd->col = col;
	return wd;
}

static struct part *new_part(struct ps *p, enum part_kind k) {
	struct part *pt = alloc(p, sizeof *pt);
	pt->kind = k;
	return pt;
}

static struct node *new_node(struct ps *p, enum node_kind k, int line,
                             int col) {
	struct node *n = alloc(p, sizeof *n);
	n->kind = k;
	n->line = line;
	n->col = col;
	return n;
}

static int enter(struct ps *p, int line, int col) {
	if (++p->cx->depth > DEPTH_MAX) {
		fail(p, line, col, 0, "too deeply nested");
		return 0;
	}
	return 1;
}

static void leave(struct ps *p) { p->cx->depth--; }

static void lex_token(struct ps *p, struct token *t);

static struct token *peek(struct ps *p) {
	if (p->nbuf == 0) {
		struct token t;
		lex_token(p, &t);
		t.end = p->pos;
		if (failed(p)) {
			p->nbuf = 0;
			t.kind = T_EOF;
		}
		p->buf[p->nbuf++] = t;
	}
	return &p->buf[p->nbuf - 1];
}

static struct token next(struct ps *p) {
	struct token t = *peek(p);
	p->nbuf--;
	p->last_end = t.end;
	return t;
}

static void pushback(struct ps *p, struct token t) {
	if (p->nbuf < TOKBUF)
		p->buf[p->nbuf++] = t;
}

static struct token peek2(struct ps *p) {
	struct token first = next(p);
	struct token second = *peek(p);
	pushback(p, first);
	return second;
}

static struct node *parse_buffer(struct ps *p, const char *src, size_t len,
                                 int line, int col) {
	struct ps q;
	memset(&q, 0, sizeof q);
	q.cx = p->cx;
	q.src = src;
	q.len = len;
	q.line = line;
	q.col = col;
	q.pend_tail = &q.pend;
	if (!enter(p, line, col))
		return NULL;
	struct node *n = parse_list(&q, T_EOF);
	leave(p);
	return failed(p) ? NULL : n;
}

static struct node *parse_sub(struct ps *p, int line, int col) {
	if (!enter(p, line, col))
		return NULL;
	struct node *n = parse_list(p, T_RPAREN);
	leave(p);
	if (failed(p))
		return NULL;
	struct token t = next(p);
	if (t.kind != T_RPAREN) {
		fail(p, line, col, t.kind == T_EOF, "$( without its )");
		return NULL;
	}
	return n;
}

static int arith_ahead(struct ps *p) {
	int d = 0;
	for (size_t i = p->pos + 3; i < p->len; i++) {
		char c = p->src[i];
		if (c == '(')
			d++;
		else if (c == ')') {
			if (d == 0)
				return i + 1 < p->len && p->src[i + 1] == ')';
			d--;
		}
	}
	return 1;
}

static void lex_arith(struct ps *p, struct wb *w) {
	int line = p->line, col = p->col;
	advn(p, 3);
	size_t start = p->pos;
	int d = 0;
	for (;;) {
		int c = peekc(p);
		if (c < 0) {
			fail(p, line, col, 1, "$(( without its ))");
			return;
		}
		if (c == '(')
			d++;
		else if (c == ')') {
			if (d == 0)
				break;
			d--;
		}
		adv(p);
	}
	struct part *pt = new_part(p, PART_ARITH);
	pt->text = arena_strndup(p->cx->arena, p->src + start, p->pos - start);
	advn(p, 2);
	wb_part(w, pt);
}

static void lex_until_brace(struct ps *p, struct wb *w, int dq, int line,
                            int col) {
	for (;;) {
		int c = peekc(p);
		if (failed(p))
			return;
		if (c < 0) {
			fail(p, line, col, 1, "${ without its }");
			return;
		}
		if (c == '}') {
			adv(p);
			return;
		}
		if (c == 0) {
			fail(p, p->line, p->col, 0, "NUL byte in the input");
			return;
		}
		if (c == '\\') {
			int n = peekat(p, 1);
			if (n == '\n') {
				advn(p, 2);
			} else if (n < 0) {
				adv(p);
			} else {
				advn(p, 2);
				wb_char(w, n, 1);
			}
		} else if (c == '\'') {
			lex_squote(p, w);
		} else if (c == '"') {
			lex_dquote(p, w);
		} else if (c == '`') {
			lex_backtick(p, w, dq);
		} else if (c == '$') {
			lex_dollar(p, w, dq);
		} else {
			wb_char(w, c, dq);
			adv(p);
		}
	}
}

static void lex_param(struct ps *p, struct wb *w, int dq) {
	int line = p->line, col = p->col;
	if (!enter(p, line, col))
		return;
	advn(p, 2);
	struct part *pt = new_part(p, PART_PARAM);
	int c = peekc(p);
	if (c == '#' && peekat(p, 1) != '}') {
		pt->op = PARAM_LEN;
		adv(p);
		c = peekc(p);
	}
	size_t start = p->pos;
	if (is_name_start(c)) {
		while (is_name_char(peekc(p)))
			adv(p);
	} else if (isdigit(c)) {
		while (isdigit(peekc(p)))
			adv(p);
	} else if (c > 0 && strchr("@*#?$!-", c)) {
		adv(p);
	} else {
		fail(p, line, col, c < 0,
		     c < 0 ? "${ without its }" : "bad ${…} substitution");
		leave(p);
		return;
	}
	pt->text = arena_strndup(p->cx->arena, p->src + start, p->pos - start);
	c = peekc(p);
	if (c == '}') {
		adv(p);
		wb_part(w, pt);
		leave(p);
		return;
	}
	if (pt->op == PARAM_LEN) {
		fail(p, line, col, c < 0,
		     c < 0 ? "${ without its }" : "bad ${#…} substitution");
		leave(p);
		return;
	}
	int c1 = peekat(p, 1);
	if (c == ':' && c1 > 0 && strchr("-=?+", c1)) {
		pt->colon = 1;
		adv(p);
		c = c1;
	}
	switch (c) {
	case '-':
		pt->op = PARAM_DEFAULT;
		break;
	case '=':
		pt->op = PARAM_ASSIGN;
		break;
	case '?':
		pt->op = PARAM_ERROR;
		break;
	case '+':
		pt->op = PARAM_ALT;
		break;
	case '%':
		pt->op = c1 == '%' ? PARAM_LSUFFIX : PARAM_SUFFIX;
		break;
	case '#':
		pt->op = c1 == '#' ? PARAM_LPREFIX : PARAM_PREFIX;
		break;
	default:
		if (c < 0 || (c == ':' && c1 < 0))
			fail(p, line, col, 1, "${ without its }");
		else
			fail(p, line, col, 0,
			     "${%s%c…} is a bash form; hermit takes the POSIX ones",
			     pt->text, c);
		leave(p);
		return;
	}
	adv(p);
	if (pt->op == PARAM_LSUFFIX || pt->op == PARAM_LPREFIX)
		adv(p);
	struct wb aw;
	wb_init(&aw, p);
	int pattern = pt->op >= PARAM_SUFFIX;
	lex_until_brace(p, &aw, pattern ? 0 : dq, line, col);
	pt->arg = wb_word(&aw, line, col);
	if (!failed(p))
		wb_part(w, pt);
	leave(p);
}

static void lex_dollar(struct ps *p, struct wb *w, int dq) {
	int line = p->line, col = p->col;
	int c1 = peekat(p, 1);
	if (c1 == '(') {
		if (peekat(p, 2) == '(' && arith_ahead(p)) {
			lex_arith(p, w);
			return;
		}
		advn(p, 2);
		struct node *n = parse_sub(p, line, col);
		if (!n)
			return;
		struct part *pt = new_part(p, PART_SUB);
		pt->sub = n;
		wb_part(w, pt);
		return;
	}
	if (c1 == '{') {
		lex_param(p, w, dq);
		return;
	}
	if (!dq && (c1 == '\'' || c1 == '"')) {
		fail(p, line, col, 0,
		     "$%c…%c is a bash quote; hermit has \\n and \\t inside \"…\"", c1,
		     c1);
		return;
	}
	if (c1 > 0 && (is_name_start(c1) || isdigit(c1) || strchr("@*#?$!-", c1))) {
		adv(p);
		size_t start = p->pos;
		if (is_name_start(c1))
			while (is_name_char(peekc(p)))
				adv(p);
		else
			adv(p);
		struct part *pt = new_part(p, PART_VAR);
		pt->text = arena_strndup(p->cx->arena, p->src + start, p->pos - start);
		if (is_name_start(c1) && peekc(p) == '[') {
			size_t k = 1;
			while (peekat(p, k) > 0 &&
			       (is_name_char(peekat(p, k)) || peekat(p, k) == '.' ||
			        peekat(p, k) == '-' || peekat(p, k) == '$'))
				k++;
			if (k > 1 && peekat(p, k) == ']') {
				pt->index =
				    arena_strndup(p->cx->arena, p->src + p->pos + 1, k - 1);
				advn(p, k + 1);
			}
		}
		wb_part(w, pt);
		return;
	}
	adv(p);
	wb_char(w, '$', dq);
}

static void lex_squote(struct ps *p, struct wb *w) {
	int line = p->line, col = p->col;
	adv(p);
	wb_quoted_empty(w);
	for (;;) {
		int c = peekc(p);
		if (c < 0) {
			fail(p, line, col, 1, "' without its closing '");
			return;
		}
		if (c == '\'') {
			if (peekat(p, 1) == '\'') {
				wb_char(w, '\'', 1);
				advn(p, 2);
				continue;
			}
			adv(p);
			return;
		}
		if (c == 0) {
			fail(p, p->line, p->col, 0, "NUL byte in the input");
			return;
		}
		wb_char(w, c, 1);
		adv(p);
	}
}

static void lex_dquote(struct ps *p, struct wb *w) {
	int line = p->line, col = p->col;
	if (!enter(p, line, col))
		return;
	adv(p);
	struct wb in;
	wb_init(&in, p);
	wb_quoted_empty(&in);
	for (;;) {
		int c = peekc(p);
		if (failed(p))
			break;
		if (c < 0) {
			fail(p, line, col, 1, "\" without its closing \"");
			break;
		}
		if (c == '"') {
			adv(p);
			break;
		}
		if (c == 0) {
			fail(p, p->line, p->col, 0, "NUL byte in the input");
			break;
		}
		if (c == '\\') {
			int n = peekat(p, 1);
			if (n == '\n') {
				advn(p, 2);
				continue;
			}
			if (n < 0) {
				fail(p, line, col, 1, "\" without its closing \"");
				break;
			}
			advn(p, 2);
			if (n == 'n')
				wb_char(&in, '\n', 1);
			else if (n == 't')
				wb_char(&in, '\t', 1);
			else if (n == '"' || n == '\\' || n == '$' || n == '`')
				wb_char(&in, n, 1);
			else {
				wb_char(&in, '\\', 1);
				wb_char(&in, n, 1);
			}
		} else if (c == '$') {
			lex_dollar(p, &in, 1);
		} else if (c == '`') {
			lex_backtick(p, &in, 1);
		} else {
			wb_char(&in, c, 1);
			adv(p);
		}
	}
	struct word *iw = wb_word(&in, line, col);
	leave(p);
	if (failed(p))
		return;
	struct part *pt = new_part(p, PART_DQ);
	pt->inner = iw->parts;
	wb_part(w, pt);
}

static void lex_backtick(struct ps *p, struct wb *w, int dq) {
	int line = p->line, col = p->col;
	adv(p);
	struct sbuf b = {0};
	for (;;) {
		int c = peekc(p);
		if (c < 0) {
			fail(p, line, col, 1, "` without its closing `");
			sb_free(&b);
			return;
		}
		if (c == '`') {
			adv(p);
			break;
		}
		if (c == '\\') {
			int n = peekat(p, 1);
			if (n == '`' || n == '\\' || n == '$' || (dq && n == '"')) {
				sb_add(&b, (char)n);
				advn(p, 2);
				continue;
			}
		}
		sb_add(&b, (char)c);
		adv(p);
	}
	struct node *n = parse_buffer(p, b.s ? b.s : "", b.len, line, col + 1);
	sb_free(&b);
	if (!n)
		return;
	struct part *pt = new_part(p, PART_SUB);
	pt->sub = n;
	wb_part(w, pt);
}

static int tilde_here(struct wb *w) {
	if (!w->any)
		return 1;
	return w->assign == 1 && w->last_unq &&
	       (w->last_char == '=' || w->last_char == ':');
}

static int lex_tilde(struct ps *p, struct wb *w) {
	size_t k = 1;
	for (;;) {
		int c = peekat(p, k);
		if (c > 0 && (isalnum(c) || c == '.' || c == '_' || c == '-'))
			k++;
		else
			break;
	}
	int c = peekat(p, k);
	if (!(c == '/' || is_delim(c) || (w->assign == 1 && c == ':')))
		return 0;
	struct part *pt = new_part(p, PART_TILDE);
	pt->text = arena_strndup(p->cx->arena, p->src + p->pos + 1, k - 1);
	advn(p, k);
	int assign = w->assign;
	wb_part(w, pt);
	w->assign = assign;
	return 1;
}

static int lex_qualifier(struct ps *p, struct wb *w) {
	if (!w->has_glob || !w->last_unq)
		return 0;
	size_t k = 1;
	while (peekat(p, k) == 'h' || peekat(p, k) == 'f' || peekat(p, k) == 'd')
		k++;
	if (k == 1 || peekat(p, k) != ')')
		return 0;
	struct part *pt = new_part(p, PART_QUAL);
	pt->text = arena_strndup(p->cx->arena, p->src + p->pos + 1, k - 1);
	advn(p, k + 1);
	wb_part(w, pt);
	return 1;
}

static struct word *lex_word(struct ps *p) {
	int line = p->line, col = p->col;
	struct wb w;
	wb_init(&w, p);
	for (;;) {
		int c = peekc(p);
		if (failed(p))
			break;
		if (c == '(' && lex_qualifier(p, &w))
			continue;
		if (is_delim(c))
			break;
		if (c == 0) {
			fail(p, p->line, p->col, 0, "NUL byte in the input");
			break;
		}
		if (c == '\\') {
			int n = peekat(p, 1);
			if (n == '\n') {
				advn(p, 2);
				continue;
			}
			adv(p);
			if (n < 0) {
				wb_char(&w, '\\', 1);
				continue;
			}
			adv(p);
			wb_char(&w, n, 1);
		} else if (c == '\'') {
			lex_squote(p, &w);
		} else if (c == '"') {
			lex_dquote(p, &w);
		} else if (c == '`') {
			lex_backtick(p, &w, 0);
		} else if (c == '$') {
			lex_dollar(p, &w, 0);
		} else if (c == '~' && tilde_here(&w) && lex_tilde(p, &w)) {
			continue;
		} else {
			wb_char(&w, c, 0);
			adv(p);
		}
	}
	return wb_word(&w, line, col);
}

static struct word *heredoc_word(struct ps *p, const char *text, size_t len,
                                 int line) {
	struct ps q;
	memset(&q, 0, sizeof q);
	q.cx = p->cx;
	q.src = text;
	q.len = len;
	q.line = line;
	q.col = 1;
	q.pend_tail = &q.pend;
	struct wb w;
	wb_init(&w, &q);
	wb_quoted_empty(&w);
	while (!failed(p)) {
		int c = peekc(&q);
		if (c < 0)
			break;
		if (c == '\\') {
			int n = peekat(&q, 1);
			if (n == '\n') {
				advn(&q, 2);
				continue;
			}
			if (n == '$' || n == '`' || n == '\\') {
				advn(&q, 2);
				wb_char(&w, n, 1);
				continue;
			}
			wb_char(&w, '\\', 1);
			adv(&q);
		} else if (c == '$') {
			lex_dollar(&q, &w, 1);
		} else if (c == '`') {
			lex_backtick(&q, &w, 0);
		} else {
			wb_char(&w, c, 1);
			adv(&q);
		}
	}
	return wb_word(&w, line, 1);
}

static void read_heredocs(struct ps *p) {
	while (p->pend && !failed(p)) {
		struct redir *r = p->pend->r;
		p->pend = p->pend->next;
		if (!p->pend)
			p->pend_tail = &p->pend;
		int line = p->line;
		size_t dlen = strlen(r->delim);
		struct sbuf b = {0};
		for (;;) {
			if (p->pos >= p->len) {
				fail(p, r->line, r->col, 1, "here-document without its %s line",
				     r->delim);
				sb_free(&b);
				return;
			}
			size_t s = p->pos, e = s;
			while (e < p->len && p->src[e] != '\n')
				e++;
			size_t skip = 0;
			if (r->strip)
				while (s + skip < e && p->src[s + skip] == '\t')
					skip++;
			const char *ln = p->src + s + skip;
			size_t n = e - s - skip;
			advn(p, e - s + (e < p->len));
			if (n == dlen && memcmp(ln, r->delim, n) == 0)
				break;
			for (size_t i = 0; i < n; i++)
				sb_add(&b, ln[i]);
			sb_add(&b, '\n');
		}
		if (r->literal) {
			struct word *w = alloc(p, sizeof *w);
			struct part *pt = new_part(p, PART_LIT);
			pt->text = arena_strndup(p->cx->arena, b.s ? b.s : "", b.len);
			pt->len = b.len;
			pt->quoted = 1;
			w->parts = pt;
			w->line = line;
			w->col = 1;
			r->target = w;
		} else {
			r->target = heredoc_word(p, b.s ? b.s : "", b.len, line);
		}
		sb_free(&b);
	}
}

static int lex_dup(struct ps *p, struct redir *r) {
	while (is_blank(peekc(p)))
		adv(p);
	int c = peekc(p);
	if (c == '-') {
		adv(p);
		r->kind = REDIR_CLOSE;
	} else if (c > 0 && isdigit(c)) {
		int v = 0;
		while (isdigit(peekc(p)) && v < 1000) {
			v = v * 10 + (peekc(p) - '0');
			adv(p);
		}
		r->kind = REDIR_DUP;
		r->to = v;
	} else {
		fail(p, r->line, r->col, c < 0, "a descriptor must follow >& and <&");
		return 0;
	}
	if (!is_delim(peekc(p))) {
		fail(p, r->line, r->col, 0, "a descriptor must follow >& and <&");
		return 0;
	}
	return 1;
}

static int word_ahead(struct ps *p, const char *s) {
	size_t n = strlen(s);
	for (size_t i = 0; i < n; i++)
		if (peekat(p, i) != (unsigned char)s[i])
			return 0;
	return is_delim(peekat(p, n));
}

static void lex_redir(struct ps *p, struct token *t, int fd, int named) {
	struct redir *r = alloc(p, sizeof *r);
	r->line = t->line;
	r->col = t->col;
	r->fd = fd;
	t->kind = T_REDIR;
	t->redir = r;
	int c = peekc(p), c1 = peekat(p, 1), c2 = peekat(p, 2);
	if (c == '<') {
		if (c1 == '<') {
			r->kind = c2 == '<' ? REDIR_HERESTRING : REDIR_HEREDOC;
			r->strip = c2 == '-';
			advn(p, c2 == '<' || c2 == '-' ? 3 : 2);
		} else if (c1 == '&') {
			advn(p, 2);
			lex_dup(p, r);
		} else if (c1 == '(') {
			fail(p, t->line, t->col, 0,
			     "<( ) is bash process substitution; hermit does not have it");
		} else if (c1 == '>') {
			fail(p, t->line, t->col, 0, "<> is not supported");
		} else {
			r->kind = REDIR_IN;
			adv(p);
		}
		if (r->fd < 0)
			r->fd = 0;
		return;
	}
	if (c1 == '>') {
		r->kind = REDIR_APPEND;
		advn(p, 2);
	} else if (c1 == '&') {
		advn(p, 2);
		lex_dup(p, r);
	} else if (c1 == '|') {
		r->kind = REDIR_OUT;
		advn(p, 2);
	} else if (c1 == '(') {
		fail(p, t->line, t->col, 0,
		     ">( ) is bash process substitution; hermit does not have it");
	} else {
		r->kind = REDIR_OUT;
		adv(p);
		if (named && fd == 2 && word_ahead(p, "out")) {
			advn(p, 3);
			r->kind = REDIR_DUP;
			r->to = 1;
		} else if (named && fd == 1 && word_ahead(p, "err")) {
			advn(p, 3);
			r->kind = REDIR_DUP;
			r->to = 2;
		}
	}
	if (r->fd < 0)
		r->fd = 1;
}

static int single_lit(struct word *w, const char **s) {
	struct part *pt = w->parts;
	if (!pt || pt->next || pt->kind != PART_LIT || pt->quoted)
		return 0;
	*s = pt->text;
	return 1;
}

static void lex_token(struct ps *p, struct token *t) {
	memset(t, 0, sizeof *t);
	for (;;) {
		int c = peekc(p);
		if (is_blank(c)) {
			adv(p);
		} else if (c == '\\' && peekat(p, 1) == '\n') {
			advn(p, 2);
		} else if (c == '#') {
			while (peekc(p) >= 0 && peekc(p) != '\n')
				adv(p);
		} else {
			break;
		}
	}
	t->line = p->line;
	t->col = p->col;
	t->off = p->pos;
	if (failed(p)) {
		t->kind = T_EOF;
		return;
	}
	int c = peekc(p), c1 = peekat(p, 1);
	switch (c) {
	case -1:
		t->kind = T_EOF;
		if (p->pend)
			fail(p, p->pend->r->line, p->pend->r->col, 1,
			     "here-document without its %s line", p->pend->r->delim);
		return;
	case '\n':
		adv(p);
		read_heredocs(p);
		t->kind = T_NEWLINE;
		return;
	case ';':
		if (c1 == ';') {
			fail(p, t->line, t->col, 0,
			     ";; belongs to case … esac; hermit has switch");
			t->kind = T_EOF;
			return;
		}
		adv(p);
		t->kind = T_SEMI;
		return;
	case '&':
		if (c1 == '&') {
			advn(p, 2);
			t->kind = T_AND;
		} else if (c1 == '>') {
			adv(p);
			lex_redir(p, t, -1, 0);
			if (t->redir->kind == REDIR_DUP || t->redir->kind == REDIR_CLOSE)
				fail(p, t->line, t->col, 0, "&>& is not supported");
			t->redir->kind =
			    t->redir->kind == REDIR_APPEND ? REDIR_BOTH_APPEND : REDIR_BOTH;
			t->redir->fd = 1;
		} else if (word_ahead(p, "&detach")) {
			advn(p, 7);
			t->kind = T_DETACH;
		} else {
			adv(p);
			t->kind = T_AMP;
		}
		return;
	case '|':
		if (c1 == '|') {
			advn(p, 2);
			t->kind = T_OR;
		} else if (c1 == '&') {
			fail(p, t->line, t->col, 0, "|& is bash; hermit has 2>&1 |");
			t->kind = T_EOF;
		} else {
			adv(p);
			t->kind = T_PIPE;
		}
		return;
	case '(':
		adv(p);
		t->kind = T_LPAREN;
		return;
	case ')':
		adv(p);
		t->kind = T_RPAREN;
		return;
	case '<':
	case '>':
		lex_redir(p, t, -1, 0);
		return;
	case '{':
		if (c1 < 0 || is_blank(c1) || c1 == '\n') {
			adv(p);
			t->kind = T_LBRACE;
			return;
		}
		break;
	case '}':
		if (is_delim(c1) || c1 == '}') {
			adv(p);
			t->kind = T_RBRACE;
			return;
		}
		break;
	}
	struct word *w = lex_word(p);
	if (failed(p)) {
		t->kind = T_EOF;
		return;
	}
	const char *s;
	int n = peekc(p);
	if ((n == '<' || n == '>') && single_lit(w, &s) && strlen(s) <= 3 &&
	    strspn(s, "0123456789") == strlen(s)) {
		lex_redir(p, t, atoi(s), 0);
		return;
	}
	if (n == '>' && single_lit(w, &s) &&
	    (strcmp(s, "err") == 0 || strcmp(s, "out") == 0)) {
		lex_redir(p, t, s[0] == 'e' ? 2 : 1, 1);
		return;
	}
	t->kind = T_WORD;
	t->word = w;
}

static int is_bare(struct word *w, const char *s) {
	const char *t;
	return w && single_lit(w, &t) && strcmp(t, s) == 0;
}

static int bare_name(struct word *w) {
	const char *t;
	return w && single_lit(w, &t) && is_name(t);
}

static int tok_word(struct token *t, const char *s) {
	return t->kind == T_WORD && is_bare(t->word, s);
}

static const char *tok_desc(struct token *t, char *buf, size_t n) {
	switch (t->kind) {
	case T_EOF:
		return "end of input";
	case T_NEWLINE:
		return "end of line";
	case T_WORD: {
		const char *s;
		if (single_lit(t->word, &s)) {
			snprintf(buf, n, "'%s'", s);
			return buf;
		}
		return "word";
	}
	case T_SEMI:
		return "';'";
	case T_AMP:
		return "'&'";
	case T_DETACH:
		return "'&detach'";
	case T_AND:
		return "'&&'";
	case T_OR:
		return "'||'";
	case T_PIPE:
		return "'|'";
	case T_LPAREN:
		return "'('";
	case T_RPAREN:
		return "')'";
	case T_LBRACE:
		return "'{'";
	case T_RBRACE:
		return "'}'";
	case T_REDIR:
		return "redirection";
	}
	return "token";
}

static void unexpected(struct ps *p, struct token *t, const char *hint) {
	char buf[64];
	fail(p, t->line, t->col, t->kind == T_EOF, "unexpected %s%s%s",
	     tok_desc(t, buf, sizeof buf), *hint ? ": " : "", hint);
}

static void skip_newlines(struct ps *p) {
	while (peek(p)->kind == T_NEWLINE)
		next(p);
}

static struct redir *parse_redir(struct ps *p) {
	struct token t = next(p);
	struct redir *r = t.redir;
	if (r->kind == REDIR_DUP || r->kind == REDIR_CLOSE)
		return r;
	struct token *w = peek(p);
	if (w->kind != T_WORD) {
		unexpected(p, w, "a redirection needs a file");
		return NULL;
	}
	struct token wt = next(p);
	if (r->kind != REDIR_HEREDOC) {
		r->target = wt.word;
		return r;
	}
	struct sbuf b = {0};
	for (struct part *pt = wt.word->parts; pt; pt = pt->next) {
		if (pt->kind != PART_LIT) {
			fail(p, wt.line, wt.col, 0,
			     "the here-document word must be plain text");
			sb_free(&b);
			return NULL;
		}
		if (pt->quoted)
			r->literal = 1;
		for (size_t i = 0; i < pt->len; i++)
			sb_add(&b, pt->text[i]);
	}
	r->delim = arena_strndup(p->cx->arena, b.s ? b.s : "", b.len);
	sb_free(&b);
	struct pend *pd = alloc(p, sizeof *pd);
	pd->r = r;
	*p->pend_tail = pd;
	p->pend_tail = &pd->next;
	return r;
}

static int parse_redirs(struct ps *p, struct redir **tail) {
	while (*tail)
		tail = &(*tail)->next;
	while (peek(p)->kind == T_REDIR) {
		struct redir *r = parse_redir(p);
		if (!r)
			return 0;
		*tail = r;
		tail = &r->next;
	}
	return 1;
}

static int split_assign(struct ps *p, struct word *w, struct assign *a) {
	struct part *pt = w->parts;
	if (!pt || pt->kind != PART_LIT || pt->quoted)
		return 0;
	char *eq = memchr(pt->text, '=', pt->len);
	if (!eq || eq == pt->text)
		return 0;
	size_t n = (size_t)(eq - pt->text);
	if (!is_name_start((unsigned char)pt->text[0]))
		return 0;
	for (size_t i = 1; i < n; i++)
		if (!is_name_char((unsigned char)pt->text[i]))
			return 0;
	if (!a)
		return 1;
	a->name = arena_strndup(p->cx->arena, pt->text, n);
	struct word *v = alloc(p, sizeof *v);
	v->line = w->line;
	v->col = w->col + (int)n + 1;
	struct part *rest = pt->next;
	if (pt->len > n + 1) {
		struct part *first = new_part(p, PART_LIT);
		first->text = arena_strndup(p->cx->arena, eq + 1, pt->len - n - 1);
		first->len = pt->len - n - 1;
		first->next = rest;
		rest = first;
	}
	v->parts = rest;
	a->value = v;
	return 1;
}

static struct assign *assigns_from(struct ps *p, struct word *w) {
	struct assign *head = NULL, **tail = &head;
	for (; w; w = w->next) {
		struct assign *a = alloc(p, sizeof *a);
		split_assign(p, w, a);
		*tail = a;
		tail = &a->next;
	}
	return head;
}

static struct node *parse_simple(struct ps *p) {
	struct token *t = peek(p);
	int line = t->line, col = t->col;
	struct word *words = NULL, **wt = &words;
	struct redir *redirs = NULL, **rt = &redirs;
	int nwords = 0;
	for (;;) {
		t = peek(p);
		if (t->kind == T_WORD) {
			struct token w = next(p);
			*wt = w.word;
			wt = &w.word->next;
			nwords++;
		} else if (t->kind == T_REDIR) {
			struct redir *r = parse_redir(p);
			if (!r)
				return NULL;
			*rt = r;
			rt = &r->next;
		} else {
			break;
		}
	}
	if (failed(p))
		return NULL;
	if (!words && !redirs) {
		unexpected(p, peek(p), "");
		return NULL;
	}
	struct node *n = new_node(p, NODE_CMD, line, col);
	n->redirs = redirs;
	if (nwords >= 2 && bare_name(words) && is_bare(words->next, "=")) {
		n->kind = NODE_ASSIGN;
		n->flag = SCOPE_NEAREST;
		n->env = alloc(p, sizeof *n->env);
		n->env->name = words->parts->text;
		n->env->list = 1;
		n->env->value = words->next->next;
		return n;
	}
	int scope = is_bare(words, "let")      ? SCOPE_LET
	            : is_bare(words, "export") ? SCOPE_EXPORT
	                                       : -1;
	if (scope >= 0 && nwords >= 3 && bare_name(words->next) &&
	    is_bare(words->next->next, "=")) {
		n->kind = NODE_ASSIGN;
		n->flag = scope;
		n->env = alloc(p, sizeof *n->env);
		n->env->name = words->next->parts->text;
		n->env->list = 1;
		n->env->value = words->next->next->next;
		return n;
	}
	struct word *w = words;
	int k = 0;
	while (w && split_assign(p, w, NULL)) {
		w = w->next;
		k++;
	}
	if (k > 0 && k == nwords) {
		n->kind = NODE_ASSIGN;
		n->flag = SCOPE_NEAREST;
		n->env = assigns_from(p, words);
		return n;
	}
	if (scope >= 0 && nwords >= 2) {
		w = words->next;
		while (w && split_assign(p, w, NULL))
			w = w->next;
		if (!w) {
			n->kind = NODE_ASSIGN;
			n->flag = scope;
			n->env = assigns_from(p, words->next);
			return n;
		}
	}
	if (k > 0) {
		struct word *rest = words;
		for (int i = 1; i < k; i++)
			rest = rest->next;
		struct word *argv = rest->next;
		rest->next = NULL;
		n->env = assigns_from(p, words);
		n->words = argv;
	} else {
		n->words = words;
	}
	return n;
}

static struct node *parse_if(struct ps *p);
static struct node *parse_if_rest(struct ps *p, struct token t,
                                  const char *form);

static struct node *parse_block(struct ps *p) {
	struct token t = next(p);
	struct node *list = parse_list(p, T_RBRACE);
	if (!list)
		return NULL;
	struct token *e = peek(p);
	if (e->kind != T_RBRACE) {
		unexpected(p, e, "{ without its }");
		return NULL;
	}
	next(p);
	struct node *n = new_node(p, NODE_BLOCK, t.line, t.col);
	n->a = list;
	return n;
}

static struct node *expect_block(struct ps *p, const char *form) {
	struct token *t = peek(p);
	if (t->kind != T_LBRACE) {
		unexpected(p, t, form);
		return NULL;
	}
	return parse_block(p);
}

static struct node *parse_if(struct ps *p) {
	struct token t = next(p);
	const char *form = "if command { … } else { … }";
	if (!enter(p, t.line, t.col))
		return NULL;
	struct node *n = parse_if_rest(p, t, form);
	leave(p);
	return n;
}

static struct node *parse_if_rest(struct ps *p, struct token t,
                                  const char *form) {
	struct node *cond = parse_and_or(p);
	if (!cond)
		return NULL;
	struct node *body = expect_block(p, form);
	if (!body)
		return NULL;
	struct node *n = new_node(p, NODE_IF, t.line, t.col);
	n->a = cond;
	n->b = body;
	struct token nl = {0};
	int skipped = 0;
	size_t end = p->last_end;
	while (peek(p)->kind == T_NEWLINE) {
		nl = next(p);
		skipped = 1;
	}
	if (tok_word(peek(p), "else")) {
		next(p);
		n->c = tok_word(peek(p), "if") ? parse_if(p) : expect_block(p, form);
		if (!n->c)
			return NULL;
	} else if (skipped) {
		pushback(p, nl);
		p->last_end = end;
	}
	return n;
}

static char *raw_until(struct ps *p, int stop, int line, int col) {
	const char *form = "for i = 0; i < n; i++ { … }";
	while (is_blank(peekc(p)))
		adv(p);
	size_t start = p->pos;
	int d = 0;
	for (;;) {
		int c = peekc(p);
		if (c < 0 || c == '\n' || c == 0) {
			fail(p, line, col, c < 0, "unexpected %s: %s",
			     c < 0 ? "end of input" : "end of line", form);
			return NULL;
		}
		if (c == '(')
			d++;
		else if (c == ')')
			d--;
		else if (d == 0 && c == stop &&
		         (stop == ';' ||
		          (p->pos > start && is_blank(p->src[p->pos - 1]))))
			break;
		adv(p);
	}
	size_t end = p->pos;
	while (end > start && is_blank(p->src[end - 1]))
		end--;
	if (stop == ';')
		adv(p);
	return arena_strndup(p->cx->arena, p->src + start, end - start);
}

static struct node *parse_for(struct ps *p) {
	struct token t = next(p);
	const char *form = "for x in list { … } or for i = 0; i < n; i++ { … }";
	struct token *v = peek(p);
	if (v->kind != T_WORD || !bare_name(v->word)) {
		unexpected(p, v, form);
		return NULL;
	}
	struct token var = next(p);
	struct node *n = new_node(p, NODE_FOR, t.line, t.col);
	n->name = var.word->parts->text;
	if (tok_word(peek(p), "=")) {
		next(p);
		n->kind = NODE_CFOR;
		char *init = raw_until(p, ';', t.line, t.col);
		n->cond = init ? raw_until(p, ';', t.line, t.col) : NULL;
		n->step = n->cond ? raw_until(p, '{', t.line, t.col) : NULL;
		if (!n->step)
			return NULL;
		size_t len = strlen(n->name) + strlen(init) + 4;
		n->init = alloc(p, len);
		snprintf(n->init, len, "%s = %s", n->name, init);
	} else if (tok_word(peek(p), "in")) {
		next(p);
		struct word **wt = &n->words;
		while (peek(p)->kind == T_WORD) {
			struct token w = next(p);
			*wt = w.word;
			wt = &w.word->next;
		}
	} else {
		unexpected(p, peek(p), form);
		return NULL;
	}
	n->a = expect_block(p, form);
	return n->a ? n : NULL;
}

static struct node *parse_while(struct ps *p) {
	struct token t = next(p);
	struct node *cond = parse_and_or(p);
	if (!cond)
		return NULL;
	struct node *body = expect_block(p, "while command { … }");
	if (!body)
		return NULL;
	struct node *n = new_node(p, NODE_WHILE, t.line, t.col);
	n->a = cond;
	n->b = body;
	return n;
}

static struct node *parse_switch(struct ps *p) {
	struct token t = next(p);
	const char *form = "switch value { case pattern { … } }";
	struct token *v = peek(p);
	if (v->kind != T_WORD) {
		unexpected(p, v, form);
		return NULL;
	}
	struct node *n = new_node(p, NODE_SWITCH, t.line, t.col);
	n->words = next(p).word;
	if (peek(p)->kind != T_LBRACE) {
		unexpected(p, peek(p), form);
		return NULL;
	}
	next(p);
	struct node **ct = &n->a;
	for (;;) {
		while (peek(p)->kind == T_NEWLINE || peek(p)->kind == T_SEMI)
			next(p);
		struct token *c = peek(p);
		if (c->kind == T_RBRACE) {
			next(p);
			return n;
		}
		if (!tok_word(c, "case")) {
			unexpected(p, c, form);
			return NULL;
		}
		struct token ct0 = next(p);
		struct node *cs = new_node(p, NODE_CASE, ct0.line, ct0.col);
		struct word **wt = &cs->words;
		while (peek(p)->kind == T_WORD) {
			struct token w = next(p);
			*wt = w.word;
			wt = &w.word->next;
		}
		if (!cs->words) {
			unexpected(p, peek(p), form);
			return NULL;
		}
		cs->a = expect_block(p, form);
		if (!cs->a)
			return NULL;
		*ct = cs;
		ct = &cs->next;
	}
}

static int fn_name(struct word *w) {
	const char *s;
	if (!single_lit(w, &s) || !*s || *s == '-' || isdigit((unsigned char)*s))
		return 0;
	for (; *s; s++)
		if (!(is_name_char((unsigned char)*s) || *s == '-'))
			return 0;
	return 1;
}

static struct node *parse_fn(struct ps *p) {
	struct token t = next(p);
	const char *form = "fn name params { … }";
	struct token *nm = peek(p);
	if (nm->kind != T_WORD || !fn_name(nm->word)) {
		unexpected(p, nm, form);
		return NULL;
	}
	struct node *n = new_node(p, NODE_FN, t.line, t.col);
	n->name = next(p).word->parts->text;
	struct word **wt = &n->words;
	while (peek(p)->kind == T_WORD) {
		struct token w = next(p);
		if (!bare_name(w.word)) {
			fail(p, w.line, w.col, 0, "a parameter is a plain name: %s", form);
			return NULL;
		}
		*wt = w.word;
		wt = &w.word->next;
	}
	n->a = expect_block(p, form);
	return n->a ? n : NULL;
}

static struct node *parse_posix_fn(struct ps *p) {
	struct token nm = next(p);
	next(p);
	struct token *r = peek(p);
	if (r->kind != T_RPAREN) {
		unexpected(p, r, "name() { … }");
		return NULL;
	}
	next(p);
	skip_newlines(p);
	struct node *n = new_node(p, NODE_FN, nm.line, nm.col);
	n->name = nm.word->parts->text;
	n->flag = 1;
	n->a = expect_block(p, "name() { … }");
	return n->a ? n : NULL;
}

static const char *posix_keyword(struct word *w) {
	static const struct {
		const char *word, *hint;
	} kw[] = {
	    {"then", "if command { … } else { … }"},
	    {"fi", "if command { … } else { … }"},
	    {"elif", "if command { … } else if command { … }"},
	    {"do", "for x in list { … } or while command { … }"},
	    {"done", "for x in list { … } or while command { … }"},
	    {"until", "while ! command { … }"},
	    {"select", "for x in list { … }"},
	    {"esac", "switch value { case pattern { … } }"},
	    {"case", "switch value { case pattern { … } }"},
	    {"else", "if command { … } else { … }"},
	    {"in", "for x in list { … }"},
	    {"function", "fn name { … } or name() { … }"},
	    {"[[", "test or [ ]"},
	};
	for (size_t i = 0; i < sizeof kw / sizeof kw[0]; i++)
		if (is_bare(w, kw[i].word))
			return kw[i].hint;
	return NULL;
}

static struct node *parse_command(struct ps *p) {
	struct token *t = peek(p);
	if (!enter(p, t->line, t->col))
		return NULL;
	struct node *n = NULL;
	int compound = 1;
	if (t->kind == T_LPAREN) {
		struct token o = next(p);
		if (peek(p)->kind == T_LPAREN) {
			fail(p, o.line, o.col, 0, "(( )) is bash; hermit has $(( ))");
		} else {
			struct node *list = parse_list(p, T_RPAREN);
			if (list) {
				struct token *e = peek(p);
				if (e->kind != T_RPAREN) {
					unexpected(p, e, "( without its )");
				} else {
					next(p);
					n = new_node(p, NODE_SUBSHELL, o.line, o.col);
					n->a = list;
				}
			}
		}
	} else if (t->kind == T_LBRACE) {
		n = parse_block(p);
	} else if (t->kind == T_WORD) {
		const char *hint;
		struct word *w0 = t->word;
		if (tok_word(t, "if")) {
			n = parse_if(p);
		} else if (tok_word(t, "for")) {
			n = parse_for(p);
		} else if (tok_word(t, "while")) {
			n = parse_while(p);
		} else if (tok_word(t, "switch")) {
			n = parse_switch(p);
		} else if (tok_word(t, "fn")) {
			n = parse_fn(p);
		} else if ((hint = posix_keyword(t->word))) {
			const char *s = t->word->parts->text;
			fail(p, t->line, t->col, 0, "%s is not hermit: %s", s, hint);
		} else if (peek2(p).kind == T_LPAREN && fn_name(w0)) {
			n = parse_posix_fn(p);
		} else {
			compound = 0;
			n = parse_simple(p);
		}
	} else if (t->kind == T_REDIR) {
		compound = 0;
		n = parse_simple(p);
	} else {
		unexpected(p, t, "");
	}
	if (n && compound && !parse_redirs(p, &n->redirs))
		n = NULL;
	leave(p);
	return failed(p) ? NULL : n;
}

static struct node *parse_pipeline(struct ps *p) {
	struct token *t = peek(p);
	int line = t->line, col = t->col;
	size_t start = t->off;
	int neg = 0;
	if (tok_word(t, "!")) {
		next(p);
		neg = 1;
	}
	struct node *first = parse_command(p);
	if (!first)
		return NULL;
	struct node *n = first, **tail = &first->next;
	int count = 1;
	while (peek(p)->kind == T_PIPE) {
		next(p);
		skip_newlines(p);
		struct node *c = parse_command(p);
		if (!c)
			return NULL;
		*tail = c;
		tail = &c->next;
		count++;
	}
	if (count > 1) {
		n = new_node(p, NODE_PIPE, line, col);
		n->a = first;
	}
	if (neg) {
		struct node *x = new_node(p, NODE_NOT, line, col);
		x->a = n;
		n = x;
	}
	if (p->last_end > start)
		n->text =
		    arena_strndup(p->cx->arena, p->src + start, p->last_end - start);
	return n;
}

static struct node *parse_and_or(struct ps *p) {
	struct node *l = parse_pipeline(p);
	while (l) {
		struct token *t = peek(p);
		if (t->kind != T_AND && t->kind != T_OR)
			break;
		struct token op = next(p);
		skip_newlines(p);
		struct node *r = parse_pipeline(p);
		if (!r)
			return NULL;
		struct node *n =
		    new_node(p, op.kind == T_AND ? NODE_AND : NODE_OR, l->line, l->col);
		n->a = l;
		n->b = r;
		l = n;
	}
	return l;
}

static struct node *parse_list(struct ps *p, enum tok stop) {
	struct node *head = NULL, **tail = &head;
	int count = 0, line = p->line, col = p->col;
	for (;;) {
		skip_newlines(p);
		struct token *t = peek(p);
		if (failed(p))
			return NULL;
		if (t->kind == stop)
			break;
		if (t->kind == T_EOF || t->kind == T_RPAREN || t->kind == T_RBRACE) {
			unexpected(p, t, "");
			return NULL;
		}
		struct node *n = parse_and_or(p);
		if (!n)
			return NULL;
		t = peek(p);
		int sep = 0;
		if (t->kind == T_AMP || t->kind == T_DETACH) {
			struct node *bg = new_node(p, NODE_BG, n->line, n->col);
			bg->flag = t->kind == T_DETACH;
			bg->a = n;
			n = bg;
			next(p);
			sep = 1;
		}
		*tail = n;
		tail = &n->next;
		count++;
		t = peek(p);
		if (t->kind == T_SEMI || t->kind == T_NEWLINE) {
			next(p);
			continue;
		}
		if (sep || t->kind == stop)
			continue;
		unexpected(p, t, "");
		return NULL;
	}
	if (count == 1)
		return head;
	struct node *seq = new_node(p, NODE_SEQ, line, col);
	seq->a = head;
	return seq;
}

struct word *parse_text(struct arena *a, const char *src, size_t len,
                        struct parse_error *err) {
	struct pctx cx = {a, err, 0, 0};
	memset(err, 0, sizeof *err);
	struct ps p;
	memset(&p, 0, sizeof p);
	p.cx = &cx;
	p.pend_tail = &p.pend;
	struct word *w = heredoc_word(&p, src, len, 1);
	return cx.failed ? NULL : w;
}

struct node *parse_program(struct arena *a, const char *src, size_t len,
                           struct parse_error *err) {
	struct pctx cx = {a, err, 0, 0};
	memset(err, 0, sizeof *err);
	struct ps p;
	memset(&p, 0, sizeof p);
	p.cx = &cx;
	p.src = src;
	p.len = len;
	p.line = 1;
	p.col = 1;
	p.pend_tail = &p.pend;
	struct node *n = parse_list(&p, T_EOF);
	return cx.failed ? NULL : n;
}
