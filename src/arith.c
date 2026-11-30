#include <ctype.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "expand.h"

#define ARITH_DEPTH 200

struct ar {
	struct expand *e;
	const char *s;
	size_t i;
	int noeval;
	int failed;
	int depth;
};

static long expr_comma(struct ar *a);
static long expr_assign(struct ar *a);

static long afail(struct ar *a, const char *fmt, ...) {
	if (!a->failed) {
		a->failed = 1;
		va_list ap;
		va_start(ap, fmt);
		vsnprintf(a->e->err, sizeof a->e->err, fmt, ap);
		va_end(ap);
	}
	return 0;
}

static void ws(struct ar *a) {
	while (isspace((unsigned char)a->s[a->i]))
		a->i++;
}

static int at(struct ar *a, const char *op) {
	ws(a);
	return strncmp(a->s + a->i, op, strlen(op)) == 0;
}

static int is_start(int c) { return isalpha(c) || c == '_'; }

static int is_char(int c) { return isalnum(c) || c == '_'; }

static int parse_number(const char *s, long *out) {
	while (isspace((unsigned char)*s))
		s++;
	int neg = 0;
	if (*s == '-' || *s == '+')
		neg = *s++ == '-';
	int base = 10;
	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
		base = 16;
		s += 2;
	} else if (s[0] == '0' && s[1]) {
		base = 8;
		s++;
	}
	if (!*s)
		return base == 8 ? (*out = 0, 1) : 0;
	unsigned long v = 0;
	for (; *s && !isspace((unsigned char)*s); s++) {
		int d = isdigit((unsigned char)*s) ? *s - '0'
		        : isxdigit((unsigned char)*s)
		            ? tolower((unsigned char)*s) - 'a' + 10
		            : 99;
		if (d >= base)
			return 0;
		v = v * (unsigned long)base + (unsigned long)d;
	}
	while (isspace((unsigned char)*s))
		s++;
	if (*s)
		return 0;
	*out = neg ? (long)(0UL - v) : (long)v;
	return 1;
}

static long get_var(struct ar *a, const char *name) {
	struct var *x = var_find(a->e->vars, name);
	if (!x || x->val.n == 0 || x->val.v[0][0] == '\0')
		return 0;
	long v;
	if (!parse_number(x->val.v[0], &v))
		return afail(a, "%s is not a number: %s", name, x->val.v[0]);
	return v;
}

static long set_var(struct ar *a, const char *name, long v) {
	if (a->noeval || a->failed)
		return v;
	char buf[32];
	snprintf(buf, sizeof buf, "%ld", v);
	char *vals[] = {buf};
	if (var_set(a->e->vars, name, vals, 1, SCOPE_NEAREST) < 0)
		afail(a, "cannot assign to %s", name);
	return v;
}

static int read_name(struct ar *a, char *buf, size_t n) {
	ws(a);
	if (!is_start((unsigned char)a->s[a->i]))
		return 0;
	size_t k = 0;
	while (is_char((unsigned char)a->s[a->i])) {
		if (k + 1 < n)
			buf[k++] = a->s[a->i];
		a->i++;
	}
	buf[k] = '\0';
	return 1;
}

static long primary(struct ar *a) {
	char name[128];
	ws(a);
	char c = a->s[a->i];
	if (c == '(') {
		a->i++;
		long v = expr_comma(a);
		if (!at(a, ")"))
			return afail(a, "missing ) in arithmetic");
		a->i++;
		return v;
	}
	if (isdigit((unsigned char)c)) {
		size_t start = a->i;
		while (isalnum((unsigned char)a->s[a->i]))
			a->i++;
		char num[64];
		size_t n = a->i - start;
		if (n >= sizeof num)
			return afail(a, "number too long in arithmetic");
		memcpy(num, a->s + start, n);
		num[n] = '\0';
		long v;
		if (!parse_number(num, &v))
			return afail(a, "bad number in arithmetic: %s", num);
		return v;
	}
	if (read_name(a, name, sizeof name)) {
		long v = get_var(a, name);
		if (at(a, "++") || at(a, "--")) {
			int inc = a->s[a->i] == '+';
			a->i += 2;
			set_var(a, name, (long)((unsigned long)v + (inc ? 1UL : -1UL)));
		}
		return v;
	}
	if (!c)
		return afail(a, "arithmetic expression ends too soon");
	return afail(a, "unexpected '%c' in arithmetic", c);
}

static long unary(struct ar *a) {
	if (++a->depth > ARITH_DEPTH)
		return afail(a, "arithmetic too deeply nested");
	long v;
	char name[128];
	if (at(a, "++") || at(a, "--")) {
		int inc = a->s[a->i] == '+';
		a->i += 2;
		if (!read_name(a, name, sizeof name))
			v = afail(a, "++ and -- need a variable");
		else
			v = set_var(
			    a, name,
			    (long)((unsigned long)get_var(a, name) + (inc ? 1UL : -1UL)));
	} else if (at(a, "+")) {
		a->i++;
		v = unary(a);
	} else if (at(a, "-")) {
		a->i++;
		v = (long)(0UL - (unsigned long)unary(a));
	} else if (at(a, "!")) {
		a->i++;
		v = !unary(a);
	} else if (at(a, "~")) {
		a->i++;
		v = ~unary(a);
	} else {
		v = primary(a);
	}
	a->depth--;
	return v;
}

struct binop {
	const char *op;
	int prec;
};

static const struct binop binops[] = {
    {"||", 1}, {"&&", 2}, {"==", 6}, {"!=", 6}, {"<=", 7}, {">=", 7},
    {"<<", 8}, {">>", 8}, {"|", 3},  {"^", 4},  {"&", 5},  {"<", 7},
    {">", 7},  {"+", 9},  {"-", 9},  {"*", 10}, {"/", 10}, {"%", 10},
};

static const struct binop *read_binop(struct ar *a) {
	ws(a);
	const char *s = a->s + a->i;
	for (size_t k = 0; k < sizeof binops / sizeof binops[0]; k++) {
		size_t n = strlen(binops[k].op);
		if (strncmp(s, binops[k].op, n) != 0)
			continue;
		int cmp = binops[k].prec == 6 || binops[k].prec == 7;
		if (!cmp && s[n] == '=' && binops[k].prec > 2)
			return NULL;
		return &binops[k];
	}
	return NULL;
}

static long apply(struct ar *a, char op0, char op1, long l, long r) {
	unsigned long ul = (unsigned long)l, ur = (unsigned long)r;
	switch (op0) {
	case '|':
		return l | r;
	case '^':
		return l ^ r;
	case '&':
		return l & r;
	case '=':
		return l == r;
	case '!':
		return l != r;
	case '<':
		if (op1 == '=')
			return l <= r;
		if (op1 == '<')
			return r < 0 || r > 63 ? afail(a, "bad shift in arithmetic")
			                       : (long)(ul << r);
		return l < r;
	case '>':
		if (op1 == '=')
			return l >= r;
		if (op1 == '>')
			return r < 0 || r > 63 ? afail(a, "bad shift in arithmetic")
			                       : l >> r;
		return l > r;
	case '+':
		return (long)(ul + ur);
	case '-':
		return (long)(ul - ur);
	case '*':
		return (long)(ul * ur);
	case '/':
	case '%':
		if (a->noeval)
			return 0;
		if (r == 0)
			return afail(a, "division by zero");
		if (l == LONG_MIN && r == -1)
			return op0 == '/' ? LONG_MIN : 0;
		return op0 == '/' ? l / r : l % r;
	}
	return afail(a, "bad operator in arithmetic");
}

static long binary(struct ar *a, int minprec) {
	long l = unary(a);
	for (;;) {
		const struct binop *op = read_binop(a);
		if (!op || op->prec < minprec || a->failed)
			break;
		a->i += strlen(op->op);
		if (op->prec <= 2) {
			int save = a->noeval;
			int skip = op->prec == 2 ? !l : !!l;
			if (skip)
				a->noeval = 1;
			long r = binary(a, op->prec + 1);
			a->noeval = save;
			l = op->prec == 2 ? (l && r) : (l || r);
			continue;
		}
		long r = binary(a, op->prec + 1);
		l = apply(a, op->op[0], op->op[1], l, r);
	}
	return l;
}

static long ternary(struct ar *a) {
	long c = binary(a, 1);
	if (!at(a, "?"))
		return c;
	a->i++;
	int save = a->noeval;
	if (!c)
		a->noeval = 1;
	long t = expr_assign(a);
	a->noeval = save;
	if (!at(a, ":"))
		return afail(a, "missing : in arithmetic");
	a->i++;
	if (c)
		a->noeval = 1;
	long f = expr_assign(a);
	a->noeval = save;
	return c ? t : f;
}

static long expr_assign(struct ar *a) {
	static const char *ops[] = {
	    "<<=", ">>=", "+=", "-=", "*=", "/=", "%=", "&=", "^=", "|=", "="};
	if (++a->depth > ARITH_DEPTH)
		return afail(a, "arithmetic too deeply nested");
	size_t save = a->i;
	char name[128];
	long v;
	if (read_name(a, name, sizeof name)) {
		ws(a);
		for (size_t k = 0; k < sizeof ops / sizeof ops[0]; k++) {
			size_t n = strlen(ops[k]);
			if (strncmp(a->s + a->i, ops[k], n) != 0)
				continue;
			if (n == 1 && a->s[a->i + 1] == '=')
				break;
			a->i += n;
			long r = expr_assign(a);
			if (n == 1) {
				v = r;
			} else {
				char o1 = ops[k][1] == '=' ? 0 : ops[k][1];
				v = apply(a, ops[k][0], o1, get_var(a, name), r);
			}
			a->depth--;
			return set_var(a, name, v);
		}
	}
	a->i = save;
	v = ternary(a);
	a->depth--;
	return v;
}

static long expr_comma(struct ar *a) {
	long v = expr_assign(a);
	while (!a->failed && at(a, ",")) {
		a->i++;
		v = expr_assign(a);
	}
	return v;
}

int arith_eval(struct expand *e, const char *expr, long *out) {
	struct ar a = {e, expr, 0, 0, 0, 0};
	ws(&a);
	if (!a.s[a.i]) {
		*out = 0;
		return 0;
	}
	long v = expr_comma(&a);
	ws(&a);
	if (!a.failed && a.s[a.i])
		afail(&a, "unexpected '%c' in arithmetic", a.s[a.i]);
	if (a.failed)
		return -1;
	*out = v;
	return 0;
}
