#ifndef HERMIT_DUMP_H
#define HERMIT_DUMP_H

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "ast.h"

struct dbuf {
	char s[16384];
	size_t n;
};

static void dp(struct dbuf *b, const char *fmt, ...) {
	if (b->n >= sizeof b->s - 1)
		return;
	va_list ap;
	va_start(ap, fmt);
	int r = vsnprintf(b->s + b->n, sizeof b->s - b->n, fmt, ap);
	va_end(ap);
	if (r > 0)
		b->n +=
		    (size_t)r < sizeof b->s - b->n ? (size_t)r : sizeof b->s - b->n - 1;
}

static void dump_text(struct dbuf *b, const char *s, size_t n) {
	for (size_t i = 0; i < n; i++) {
		if (s[i] == '\n')
			dp(b, "\\n");
		else if (s[i] == '\t')
			dp(b, "\\t");
		else if (s[i] == '\\')
			dp(b, "\\\\");
		else
			dp(b, "%c", s[i]);
	}
}

static void dump_node(struct dbuf *b, struct node *n);
static void dump_word(struct dbuf *b, struct word *w);

static void dump_parts(struct dbuf *b, struct part *pt) {
	static const char *ops[] = {"",  "",  "-",  "=", "?",
	                            "+", "%", "%%", "#", "##"};
	for (; pt; pt = pt->next) {
		switch (pt->kind) {
		case PART_LIT:
			if (pt->quoted)
				dp(b, "'");
			dump_text(b, pt->text, pt->len);
			if (pt->quoted)
				dp(b, "'");
			break;
		case PART_VAR:
			dp(b, "$%s", pt->text);
			if (pt->index)
				dp(b, "[%s]", pt->index);
			break;
		case PART_PARAM:
			dp(b, "${%s%s%s%s", pt->op == PARAM_LEN ? "#" : "", pt->text,
			   pt->colon ? ":" : "", ops[pt->op]);
			if (pt->arg)
				dump_word(b, pt->arg);
			dp(b, "}");
			break;
		case PART_SUB:
			dp(b, "$(");
			dump_node(b, pt->sub);
			dp(b, ")");
			break;
		case PART_ARITH:
			dp(b, "$((%s))", pt->text);
			break;
		case PART_TILDE:
			dp(b, "~%s", pt->text);
			break;
		case PART_DQ:
			dp(b, "\"");
			dump_parts(b, pt->inner);
			dp(b, "\"");
			break;
		case PART_QUAL:
			dp(b, "(%s)", pt->text);
			break;
		}
	}
}

static void dump_word(struct dbuf *b, struct word *w) {
	dump_parts(b, w->parts);
}

static void dump_words(struct dbuf *b, struct word *w) {
	for (; w; w = w->next) {
		dp(b, " ");
		dump_word(b, w);
	}
}

static void dump_redirs(struct dbuf *b, struct redir *r) {
	for (; r; r = r->next) {
		dp(b, " ");
		switch (r->kind) {
		case REDIR_IN:
			dp(b, "%d<", r->fd);
			break;
		case REDIR_OUT:
			dp(b, "%d>", r->fd);
			break;
		case REDIR_APPEND:
			dp(b, "%d>>", r->fd);
			break;
		case REDIR_DUP:
			dp(b, "%d>&%d", r->fd, r->to);
			continue;
		case REDIR_CLOSE:
			dp(b, "%d>&-", r->fd);
			continue;
		case REDIR_BOTH:
			dp(b, "&>");
			break;
		case REDIR_BOTH_APPEND:
			dp(b, "&>>");
			break;
		case REDIR_HEREDOC:
			dp(b, "%d<<%s%s[", r->fd, r->strip ? "-" : "", r->delim);
			if (r->target)
				dump_word(b, r->target);
			dp(b, "]");
			continue;
		case REDIR_HERESTRING:
			dp(b, "%d<<<", r->fd);
			break;
		}
		dump_word(b, r->target);
	}
}

static void dump_list(struct dbuf *b, const char *tag, struct node *n) {
	dp(b, "(%s", tag);
	for (; n; n = n->next) {
		dp(b, " ");
		dump_node(b, n);
	}
	dp(b, ")");
}

static void dump_node(struct dbuf *b, struct node *n) {
	if (!n) {
		dp(b, "nil");
		return;
	}
	switch (n->kind) {
	case NODE_CMD:
		dp(b, "(cmd");
		for (struct assign *a = n->env; a; a = a->next) {
			dp(b, " %s=", a->name);
			dump_word(b, a->value);
		}
		dump_words(b, n->words);
		dump_redirs(b, n->redirs);
		dp(b, ")");
		return;
	case NODE_ASSIGN:
		dp(b, "(%s",
		   n->flag == SCOPE_LET      ? "let"
		   : n->flag == SCOPE_EXPORT ? "export"
		                             : "assign");
		for (struct assign *a = n->env; a; a = a->next) {
			if (a->list) {
				dp(b, " %s =", a->name);
				dump_words(b, a->value);
			} else {
				dp(b, " %s=", a->name);
				dump_word(b, a->value);
			}
		}
		dump_redirs(b, n->redirs);
		dp(b, ")");
		return;
	case NODE_PIPE:
		dump_list(b, "pipe", n->a);
		return;
	case NODE_SEQ:
		dump_list(b, "seq", n->a);
		return;
	case NODE_AND:
	case NODE_OR:
		dp(b, "(%s ", n->kind == NODE_AND ? "and" : "or");
		dump_node(b, n->a);
		dp(b, " ");
		dump_node(b, n->b);
		dp(b, ")");
		return;
	case NODE_NOT:
	case NODE_BG:
		dp(b, "(%s ", n->kind == NODE_NOT ? "not" : n->flag ? "detach" : "bg");
		dump_node(b, n->a);
		dp(b, ")");
		return;
	case NODE_BLOCK:
	case NODE_SUBSHELL:
		dp(b, "(%s ", n->kind == NODE_BLOCK ? "block" : "sub");
		dump_node(b, n->a);
		dump_redirs(b, n->redirs);
		dp(b, ")");
		return;
	case NODE_IF:
		dp(b, "(if ");
		dump_node(b, n->a);
		dp(b, " ");
		dump_node(b, n->b);
		if (n->c) {
			dp(b, " ");
			dump_node(b, n->c);
		}
		dp(b, ")");
		return;
	case NODE_FOR:
		dp(b, "(for %s [", n->name);
		for (struct word *w = n->words; w; w = w->next) {
			dump_word(b, w);
			if (w->next)
				dp(b, " ");
		}
		dp(b, "] ");
		dump_node(b, n->a);
		dp(b, ")");
		return;
	case NODE_CFOR:
		dp(b, "(cfor \"%s\" \"%s\" \"%s\" ", n->init, n->cond, n->step);
		dump_node(b, n->a);
		dp(b, ")");
		return;
	case NODE_WHILE:
		dp(b, "(while ");
		dump_node(b, n->a);
		dp(b, " ");
		dump_node(b, n->b);
		dp(b, ")");
		return;
	case NODE_SWITCH:
		dp(b, "(switch ");
		dump_word(b, n->words);
		for (struct node *c = n->a; c; c = c->next) {
			dp(b, " (case [");
			for (struct word *w = c->words; w; w = w->next) {
				dump_word(b, w);
				if (w->next)
					dp(b, " ");
			}
			dp(b, "] ");
			dump_node(b, c->a);
			dp(b, ")");
		}
		dp(b, ")");
		return;
	case NODE_CASE:
		dp(b, "(case)");
		return;
	case NODE_FN:
		dp(b, "(fn %s%s [", n->name, n->flag ? "()" : "");
		for (struct word *w = n->words; w; w = w->next) {
			dump_word(b, w);
			if (w->next)
				dp(b, " ");
		}
		dp(b, "] ");
		dump_node(b, n->a);
		dp(b, ")");
		return;
	}
}

#endif
