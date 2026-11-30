#include <ctype.h>
#include <fnmatch.h>
#include <limits.h>
#include <regex.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

#include "arena.h"
#include "strops.h"

void ob_add(struct obuf *b, char c) { ob_addn(b, &c, 1); }

void ob_addn(struct obuf *b, const char *s, size_t n) {
	if (b->n + n + 1 > b->cap) {
		size_t cap = b->cap ? b->cap : 64;
		while (cap < b->n + n + 1)
			cap *= 2;
		b->s = xrealloc(b->s, cap);
		b->cap = cap;
	}
	memcpy(b->s + b->n, s, n);
	b->n += n;
	b->s[b->n] = '\0';
}

void ob_adds(struct obuf *b, const char *s) { ob_addn(b, s, strlen(s)); }

void ob_free(struct obuf *b) {
	free(b->s);
	b->s = NULL;
	b->n = b->cap = 0;
}

static int odigit(char c) { return c >= '0' && c <= '7'; }

static int hexval(char c) {
	if (isdigit((unsigned char)c))
		return c - '0';
	if (isxdigit((unsigned char)c))
		return tolower((unsigned char)c) - 'a' + 10;
	return -1;
}

int str_unescape(struct obuf *b, const char *s) {
	static const char from[] = "abefnrtv\\";
	static const char to[] = "\a\b\033\f\n\r\t\v\\";
	for (; *s; s++) {
		if (*s != '\\' || !s[1]) {
			ob_add(b, *s);
			continue;
		}
		s++;
		const char *k = strchr(from, *s);
		if (k) {
			ob_add(b, to[k - from]);
		} else if (*s == 'c') {
			return 1;
		} else if (*s == '0') {
			int v = 0;
			for (int i = 0; i < 3 && odigit(s[1]); i++)
				v = v * 8 + (*++s - '0');
			ob_add(b, (char)v);
		} else if (*s == 'x' && hexval(s[1]) >= 0) {
			int v = hexval(*++s);
			if (hexval(s[1]) >= 0)
				v = v * 16 + hexval(*++s);
			ob_add(b, (char)v);
		} else {
			ob_add(b, '\\');
			ob_add(b, *s);
		}
	}
	return 0;
}

char *str_path_clean(const char *path) {
	size_t n = strlen(path);
	char *out = xmalloc(n + 2);
	size_t k = 0;
	const char *p = path;
	while (*p) {
		while (*p == '/')
			p++;
		const char *start = p;
		while (*p && *p != '/')
			p++;
		size_t len = (size_t)(p - start);
		if (len == 0 || (len == 1 && start[0] == '.'))
			continue;
		if (len == 2 && start[0] == '.' && start[1] == '.') {
			while (k > 0 && out[k - 1] != '/')
				k--;
			if (k > 0)
				k--;
			continue;
		}
		out[k++] = '/';
		memcpy(out + k, start, len);
		k += len;
	}
	if (k == 0)
		out[k++] = '/';
	out[k] = '\0';
	return out;
}

struct sopts {
	int on[128];
	const char *val[128];
};

static int sfail(char *err, size_t errn, const char *fmt, ...) {
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(err, errn, fmt, ap);
	va_end(ap);
	return 2;
}

static int sgetopt(int argc, char **argv, int *i, const char *spec,
                   struct sopts *o, char *err, size_t errn) {
	memset(o, 0, sizeof *o);
	while (*i < argc) {
		const char *a = argv[*i];
		if (strcmp(a, "--") == 0) {
			(*i)++;
			return 0;
		}
		if (a[0] != '-' || !a[1])
			return 0;
		(*i)++;
		for (const char *c = a + 1; *c; c++) {
			const char *k = (unsigned char)*c < 128 ? strchr(spec, *c) : NULL;
			if (!k || *c == ':')
				return sfail(err, errn, "unknown option -%c", *c);
			o->on[(int)*c] = 1;
			if (k[1] != ':')
				continue;
			if (c[1]) {
				o->val[(int)*c] = c + 1;
			} else if (*i < argc) {
				o->val[(int)*c] = argv[(*i)++];
			} else {
				return sfail(err, errn, "-%c needs a value", *c);
			}
			break;
		}
	}
	return 0;
}

static int snum(const char *s, long *out) {
	char *end;
	long v = strtol(s, &end, 10);
	if (!*s || *end)
		return -1;
	*out = v;
	return 0;
}

static size_t u8len(const char *s) {
	size_t n = 0;
	for (; *s; s++)
		if (((unsigned char)*s & 0xc0) != 0x80)
			n++;
	return n;
}

static size_t u8off(const char *s, size_t cp) {
	size_t i = 0;
	for (; s[i] && cp > 0; cp--) {
		i++;
		while (((unsigned char)s[i] & 0xc0) == 0x80)
			i++;
	}
	return i;
}

static void map_case(struct obuf *b, const char *s, int up) {
	mbstate_t st;
	memset(&st, 0, sizeof st);
	size_t n = strlen(s);
	while (n > 0) {
		wchar_t wc;
		size_t r = mbrtowc(&wc, s, n, &st);
		if (r == (size_t)-1 || r == (size_t)-2 || r == 0) {
			memset(&st, 0, sizeof st);
			ob_add(b, *s);
			s++;
			n--;
			continue;
		}
		wint_t m = up ? towupper((wint_t)wc) : towlower((wint_t)wc);
		char mb[MB_LEN_MAX];
		mbstate_t ost;
		memset(&ost, 0, sizeof ost);
		size_t w = wcrtomb(mb, (wchar_t)m, &ost);
		if (w == (size_t)-1)
			ob_addn(b, s, r);
		else
			ob_addn(b, mb, w);
		s += r;
		n -= r;
	}
}

static void push_ob(struct strlist *out, struct obuf *b) {
	sl_push(out, b->s ? b->s : "", b->n);
	b->n = 0;
	if (b->s)
		b->s[0] = '\0';
}

static void trim_one(struct obuf *b, const char *s, const char *chars, int left,
                     int right) {
	size_t start = 0, end = strlen(s);
	if (left)
		while (start < end && strchr(chars, s[start]))
			start++;
	if (right)
		while (end > start && strchr(chars, s[end - 1]))
			end--;
	ob_addn(b, s + start, end - start);
}

static void split_one(struct strlist *out, const char *s, const char *sep,
                      long max, int right) {
	size_t sl = strlen(sep), n = strlen(s);
	if (sl == 0) {
		size_t i = 0;
		long done = 0;
		while (i < n) {
			if (max >= 0 && done >= max) {
				sl_push(out, s + i, n - i);
				return;
			}
			size_t j = i + 1;
			while (j < n && ((unsigned char)s[j] & 0xc0) == 0x80)
				j++;
			sl_push(out, s + i, j - i);
			i = j;
			done++;
		}
		return;
	}
	if (!right) {
		long done = 0;
		const char *p = s, *q;
		while ((max < 0 || done < max) && (q = strstr(p, sep))) {
			sl_push(out, p, (size_t)(q - p));
			p = q + sl;
			done++;
		}
		sl_pushs(out, p);
		return;
	}
	struct strlist rev = {0};
	size_t end = n;
	long done = 0;
	while ((max < 0 || done < max) && end >= sl) {
		size_t k = end - sl;
		for (;;) {
			if (memcmp(s + k, sep, sl) == 0)
				break;
			if (k == 0) {
				k = SIZE_MAX;
				break;
			}
			k--;
		}
		if (k == SIZE_MAX)
			break;
		sl_push(&rev, s + k + sl, end - k - sl);
		end = k;
		done++;
	}
	sl_push(out, s, end);
	for (size_t i = rev.n; i-- > 0;)
		sl_pushs(out, rev.v[i]);
	sl_free(&rev);
}

static void add_groups(struct obuf *b, const char *s, const char *rep,
                       regmatch_t *m) {
	for (const char *r = rep; *r; r++) {
		if (*r == '\\' && r[1] >= '0' && r[1] <= '9') {
			int g = *++r - '0';
			if (m[g].rm_so >= 0)
				ob_addn(b, s + m[g].rm_so, (size_t)(m[g].rm_eo - m[g].rm_so));
		} else if (*r == '\\' && r[1] == '\\') {
			ob_add(b, *++r);
		} else {
			ob_add(b, *r);
		}
	}
}

static void re_replace(struct obuf *b, regex_t *re, const char *s,
                       const char *rep, int all) {
	size_t off = 0;
	int eflags = 0;
	regmatch_t m[10];
	for (;;) {
		if (regexec(re, s + off, 10, m, eflags) != 0)
			break;
		ob_addn(b, s + off, (size_t)m[0].rm_so);
		add_groups(b, s + off, rep, m);
		size_t end = off + (size_t)m[0].rm_eo;
		if (m[0].rm_eo == m[0].rm_so) {
			if (!s[end]) {
				off = end;
				break;
			}
			ob_add(b, s[end]);
			end++;
		}
		off = end;
		eflags = REG_NOTBOL;
		if (!all)
			break;
	}
	ob_adds(b, s + off);
}

static void lit_replace(struct obuf *b, const char *s, const char *pat,
                        const char *rep, int all) {
	size_t pl = strlen(pat);
	const char *q;
	while (pl && (q = strstr(s, pat))) {
		ob_addn(b, s, (size_t)(q - s));
		ob_adds(b, rep);
		s = q + pl;
		if (!all)
			break;
	}
	ob_adds(b, s);
}

static const char *const subcmds[] = {"length", "lower", "upper",   "trim",
                                      "join",   "split", "replace", "match",
                                      "sub",    "repeat"};

static const char *specs[] = {"",    "",   "",    "lrc:", "",
                              "m:r", "ar", "rvq", "s:l:", "n:"};

static const int nfixed[] = {0, 0, 0, 0, 1, 1, 2, 1, 0, 0};

int str_string(int argc, char **argv, line_reader rd, void *ctx,
               struct strlist *out, char *err, size_t errn) {
	err[0] = '\0';
	if (argc < 2)
		return sfail(err, errn,
		             "a subcommand is needed: length, lower, "
		             "upper, trim, join, split, replace, match, "
		             "sub or repeat");
	int sc = -1;
	for (size_t k = 0; k < sizeof subcmds / sizeof subcmds[0]; k++)
		if (strcmp(argv[1], subcmds[k]) == 0)
			sc = (int)k;
	if (sc < 0)
		return sfail(err, errn, "unknown subcommand %s", argv[1]);
	int i = 2;
	struct sopts o;
	if (sgetopt(argc, argv, &i, specs[sc], &o, err, errn))
		return 2;
	if (argc - i < nfixed[sc])
		return sfail(err, errn, "%s needs %s", subcmds[sc],
		             nfixed[sc] == 2 ? "a pattern and a replacement"
		             : sc == 7       ? "a pattern"
		                             : "a separator");
	char **fixed = argv + i;
	i += nfixed[sc];
	struct strlist in = {0};
	char **strs = argv + i;
	size_t ns = (size_t)(argc - i);
	if (ns == 0 && rd) {
		if (rd(ctx, &in) < 0) {
			sl_free(&in);
			return sfail(err, errn, "cannot read the standard input");
		}
		strs = in.v;
		ns = in.n;
	}
	int status = 0;
	struct obuf b = {0};
	regex_t re;
	int have_re = 0;
	if ((sc == 6 || sc == 7) && o.on['r']) {
		int rc =
		    regcomp(&re, fixed[0], REG_EXTENDED | (sc == 7 ? REG_NOSUB : 0));
		if (rc) {
			char msg[128];
			regerror(rc, &re, msg, sizeof msg);
			status = sfail(err, errn, "bad regular expression: %s", msg);
			goto done;
		}
		have_re = 1;
	}
	long num = 0, len = -1;
	if (sc == 5) {
		num = -1;
		if (o.val['m'] && (snum(o.val['m'], &num) < 0 || num < 0)) {
			status = sfail(err, errn, "bad number for -m: %s", o.val['m']);
			goto done;
		}
	} else if (sc == 8) {
		num = 1;
		if (o.val['s'] && (snum(o.val['s'], &num) < 0 || num == 0)) {
			status = sfail(err, errn, "bad start for -s: %s", o.val['s']);
			goto done;
		}
		if (o.val['l'] && (snum(o.val['l'], &len) < 0 || len < 0)) {
			status = sfail(err, errn, "bad length for -l: %s", o.val['l']);
			goto done;
		}
	} else if (sc == 9) {
		if (!o.val['n'] || snum(o.val['n'], &num) < 0 || num < 0) {
			status = sfail(err, errn, "repeat needs -n and a count");
			goto done;
		}
	}
	if (sc == 4) {
		for (size_t k = 0; k < ns; k++) {
			if (k)
				ob_adds(&b, fixed[0]);
			ob_adds(&b, strs[k]);
		}
		if (ns)
			push_ob(out, &b);
		goto done;
	}
	int matched = 0;
	for (size_t k = 0; k < ns; k++) {
		const char *s = strs[k];
		switch (sc) {
		case 0: {
			char buf[32];
			snprintf(buf, sizeof buf, "%zu", u8len(s));
			sl_pushs(out, buf);
			break;
		}
		case 1:
		case 2:
			map_case(&b, s, sc == 2);
			push_ob(out, &b);
			break;
		case 3: {
			int l = o.on['l'], r = o.on['r'];
			if (!l && !r)
				l = r = 1;
			trim_one(&b, s, o.val['c'] ? o.val['c'] : " \t\n\r\v\f", l, r);
			push_ob(out, &b);
			break;
		}
		case 5:
			split_one(out, s, fixed[0], num, o.on['r']);
			break;
		case 6:
			if (have_re)
				re_replace(&b, &re, s, fixed[1], o.on['a']);
			else
				lit_replace(&b, s, fixed[0], fixed[1], o.on['a']);
			push_ob(out, &b);
			break;
		case 7: {
			int m = have_re ? regexec(&re, s, 0, NULL, 0) == 0
			                : fnmatch(fixed[0], s, 0) == 0;
			if (m != o.on['v']) {
				matched = 1;
				if (!o.on['q'])
					sl_pushs(out, s);
			}
			break;
		}
		case 8: {
			long n = (long)u8len(s);
			long start = num > 0 ? num - 1 : n + num;
			if (start < 0)
				start = 0;
			if (start > n)
				start = n;
			long end = len < 0 || len > n - start ? n : start + len;
			size_t a = u8off(s, (size_t)start), z = u8off(s, (size_t)end);
			sl_push(out, s + a, z - a);
			break;
		}
		case 9:
			if (*s && (size_t)num > ((size_t)16 << 20) / strlen(s)) {
				status = sfail(err, errn, "repeat result is too large");
				goto done;
			}
			for (long r = 0; r < num; r++)
				ob_adds(&b, s);
			push_ob(out, &b);
			break;
		}
	}
	if (sc == 7 && !matched)
		status = 1;
done:
	if (have_re)
		regfree(&re);
	ob_free(&b);
	sl_free(&in);
	return status;
}
