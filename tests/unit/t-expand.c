#include "arena.c"
#include "arith.c"
#include "expand.c"
#include "parse.c"
#include "test.h"
#include "vars.c"

static const struct {
	const char *path;
	int dir, link;
} fs[] = {
    {"src", 1, 0},
    {"src/sub", 1, 0},
    {"docs", 1, 0},
    {".git", 1, 0},
    {"a.c", 0, 0},
    {"b.c", 0, 0},
    {".hidden.c", 0, 0},
    {"notes.txt", 0, 0},
    {"src/main.c", 0, 0},
    {"src/util.c", 0, 0},
    {"src/sub/deep.c", 0, 0},
    {"docs/readme.md", 0, 0},
    {".git/config", 0, 0},
    {"linkdir", 1, 1},
    {"linkdir/x.c", 0, 0},
    {"[x].txt", 0, 0},
};

static const char *norm(const char *p) {
	while (p[0] == '.' && p[1] == '/')
		p += 2;
	if (strcmp(p, ".") == 0)
		return "";
	return p;
}

static int fake_list(void *ctx, const char *dir, dir_entry_fn each, void *arg) {
	(void)ctx;
	const char *d = norm(dir);
	size_t dl = strlen(d);
	for (size_t i = 0; i < sizeof fs / sizeof fs[0]; i++) {
		const char *p = fs[i].path;
		if (dl) {
			if (strncmp(p, d, dl) != 0 || p[dl] != '/')
				continue;
			p += dl + 1;
		}
		if (strchr(p, '/'))
			continue;
		each(arg, p, fs[i].dir, fs[i].link);
	}
	return 0;
}

static int fake_stat(void *ctx, const char *path, int *is_dir) {
	(void)ctx;
	const char *p = norm(path);
	if (!*p) {
		*is_dir = 1;
		return 0;
	}
	for (size_t i = 0; i < sizeof fs / sizeof fs[0]; i++) {
		if (strcmp(fs[i].path, p) == 0) {
			*is_dir = fs[i].dir;
			return 0;
		}
	}
	return -1;
}

static int fake_sub(void *ctx, struct node *n, char **out, size_t *len) {
	struct expand *e = ctx;
	const char *name =
	    n && n->kind == NODE_CMD && n->words ? n->words->parts->text : "";
	const char *text = "";
	if (strcmp(name, "two") == 0)
		text = "line1\nline2\n";
	else if (strcmp(name, "blank") == 0)
		text = "a\n\nb\n\n\n";
	else if (strcmp(name, "spaced") == 0)
		text = "a b c";
	else if (strcmp(name, "fail") == 0) {
		snprintf(e->err, sizeof e->err, "cannot run fail");
		return -1;
	}
	*len = strlen(text);
	*out = malloc(*len + 1);
	memcpy(*out, text, *len + 1);
	return strcmp(name, "false") == 0 ? 1 : 0;
}

static const char *fake_home(void *ctx, const char *user) {
	(void)ctx;
	if (!user)
		return "/home/fallback";
	return strcmp(user, "bob") == 0 ? "/home/bob" : NULL;
}

static const struct expand_ops ops = {fake_sub, fake_list, fake_stat,
                                      fake_home};

static struct vars vars;
static struct arena ar;
static char *args[] = {"a", "b c", NULL};
static struct frame frame = {"script", args, 2};
static struct expand ex;

static void setv(const char *name, int n, ...) {
	char *vals[8];
	va_list ap;
	va_start(ap, n);
	for (int i = 0; i < n; i++)
		vals[i] = va_arg(ap, char *);
	va_end(ap);
	var_set(&vars, name, vals, (size_t)n, SCOPE_NEAREST);
}

static const char *run(const char *words, int glob) {
	static char out[4096];
	char src[1024];
	snprintf(src, sizeof src, ": %s", words);
	struct parse_error pe;
	struct node *n = parse_program(&ar, src, strlen(src), &pe);
	if (!n || n->kind != NODE_CMD) {
		snprintf(out, sizeof out, "parse error: %s", pe.msg);
		return out;
	}
	struct strlist l = {0};
	if (expand_words(&ex, n->words->next, glob, &l) < 0) {
		snprintf(out, sizeof out, "error: %s", ex.err);
		sl_free(&l);
		return out;
	}
	size_t k = 0;
	out[0] = '\0';
	for (size_t i = 0; i < l.n; i++)
		k += (size_t)snprintf(out + k, sizeof out - k, "%s%s", i ? "|" : "",
		                      l.v[i][0] ? l.v[i] : "''");
	sl_free(&l);
	return out;
}

static void xw(const char *words, const char *want) {
	const char *got = run(words, 1);
	if (strcmp(got, want) == 0) {
		test_pass++;
		printf("ok - %s\n", words);
	} else {
		test_fail++;
		printf("not ok - %s\n#   got:  %s\n#   want: %s\n", words, got, want);
	}
}

static void t_lists(void) {
	xw("a 'b c'", "a|b c");
	xw("$x", "a|b");
	xw("-I$dirs", "-Ix|-Iy");
	xw("-I$empty", "");
	xw("$dri/", "a/|b/");
	xw("$x$dri", "aa|ab|ba|bb");
	xw("\"$x\"", "a b");
	xw("\"$empty\"", "''");
	xw("'$x'", "$x");
	xw("$e1", "''");
	xw("x$e1", "x");
	xw("$x[1] $x[-1] $x[2..1] $x[9] $x[1..9]", "a|b|b|a|a|b");
	xw("$x[$one]", "a");
	xw("$x[0]", "error: bad index [0]: lists start at 1");
	xw("$p", "*.c");
	xw("$nope", "");
}

static void t_params(void) {
	xw("${f}", "archive.tar.gz");
	xw("${#f} ${#x}", "14|3");
	xw("${f%%.*} ${f#*.} ${f%.*} ${f##*.}", "archive|tar.gz|archive.tar|gz");
	xw("${files%.c}", "a|b");
	xw("\"${files%.c}\"", "a b");
	xw("\"${f%%.*}\" \"${f#*.}\" \"${f#'*'}\"",
	   "archive|tar.gz|archive.tar.gz");
	xw("${nope:-d} ${nope-d} ${e1:-d} ${empty:-d} ${x:-d}", "d|d|d|d|a|b");
	xw("${e1-d}", "''");
	xw("${x:+alt} ${nope:+alt}", "alt");
	xw("\"${nope:+alt}\"", "''");
	xw("${nope:-a b}", "a b");
	xw("${nope:-$x}", "a|b");
	xw("${new:=v} $new", "v|v");
	xw("${nope:?it is missing}", "error: nope: it is missing");
	xw("${nope?}", "error: nope is not set");
	xw("${f%.\"*\"}", "archive.tar.gz");
	xw("${1:-d} $1 $2 ${3:-none}", "a|a|b c|none");
}

static void t_positional(void) {
	xw("\"$@\"", "a|b c");
	xw("\"x$@y\"", "xa|b cy");
	xw("$@", "a|b c");
	xw("\"$*\"", "a b c");
	xw("$argv $# $0", "a|b c|2|script");
	xw("$? $status", "3|3");
	frame.nargs = 0;
	xw("\"$@\"", "");
	xw("\"x$@\"", "x");
	frame.nargs = 2;
}

static void t_substitutions(void) {
	xw("$(two)", "line1|line2");
	xw("\"$(two)\"", "line1\nline2");
	xw("x$(two)", "xline1|xline2");
	xw("$(empty)", "");
	xw("\"$(empty)\"", "''");
	xw("$(blank)", "a|''|b");
	xw("$(spaced)", "a b c");
	xw("`two`", "line1|line2");
	xw("$(fail)", "error: cannot run fail");
}

static void t_tildes(void) {
	xw("~ ~/x ~bob ~bob/y ~nobody a~b", "/home/u|/home/u/x|/home/bob|/home/bob/"
	                                    "y|~nobody|a~b");
	xw("'~' \"~\"", "~|~");
}

static void t_arith(void) {
	xw("$((1 + 2 * 3)) $((i + 1)) $(($i * 2))", "7|6|10");
	xw("$((0x10 + 010)) $((-7 % 3)) $((7 / -2)) $((~0)) $((1 << 3))",
	   "24|-1|-3|-1|8");
	xw("$((1 ? 2 : 3)) $((0 ? 2 : 3)) $((2 > 1 && 3 > 4)) $((0 || 5))",
	   "2|3|0|1");
	xw("$((n = 2, n * 3)) $n", "6|2");
	xw("$((n += 5)) $((n++)) $n $((--n))", "7|7|8|7");
	xw("$((0 && (z = 9))) ${z:-unset}", "0|unset");
	xw("$((1 / 0))", "error: division by zero");
	xw("$((08))", "error: bad number in arithmetic: 08");
	xw("$((word))", "error: word is not a number: hello");
	xw("$((1 +))", "error: arithmetic expression ends too soon");
	xw("$((unset_var + 1))", "1");
	xw("$((9223372036854775807 + 1))", "-9223372036854775808");
}

static void t_braces(void) {
	xw("{a,b}", "a|b");
	xw("x{a,b}y", "xay|xby");
	xw("{a,b}{1,2}", "a1|a2|b1|b2");
	xw("{1..3} {3..1} {01..03} {a..c} {1..10..4}",
	   "1|2|3|3|2|1|01|02|03|a|b|c|1|5|9");
	xw("{a,{b,c}}", "a|b|c");
	xw("file.txt{,.bak}", "file.txt|file.txt.bak");
	xw("{} {a} '{a,b}' \"{a,b}\" {a..} {,}", "{}|{a}|{a,b}|{a,b}|{a..}");
	xw("{$x,z}", "a|b|z");
	xw("{a,b", "{a,b");
	xw("{a{b,c}}", "{ab}|{ac}");
}

static void t_globs(void) {
	xw("*.c", "a.c|b.c");
	xw("*.c(h)", ".hidden.c|a.c|b.c");
	xw("**/*.c", "a.c|b.c|src/main.c|src/sub/deep.c|src/util.c");
	xw("src/*", "src/main.c|src/sub|src/util.c");
	xw("*(d)", "docs|linkdir|src");
	xw("*(f)", "[x].txt|a.c|b.c|notes.txt");
	xw("*/", "docs/|linkdir/|src/");
	xw("./*.c", "./a.c|./b.c");
	xw("src/*/deep.c", "src/sub/deep.c");
	xw("[ab].c [!a].c", "a.c|b.c|b.c");
	xw("'*.c' \"*.c\" \\*.c", "*.c|*.c|*.c");
	xw("$p", "*.c");
	xw("*.zz", "error: no matches for *.zz");
	xw("[xchroot /mnt]", "[xchroot|/mnt]");
	xw("'['x'].txt'", "[x].txt");
	xw("{a,b}.c", "a.c|b.c");
	xw("*.{c,txt}", "a.c|b.c|[x].txt|notes.txt");
	xw("\"$x\"*.c", "error: no matches for a b*.c");
}

static void t_strict(void) {
	ex.strict = 1;
	xw("$nope", "error: nope is not set");
	xw("${nope}", "error: nope is not set");
	xw("$3", "error: 3 is not set");
	xw("${nope:-ok} ${nope-ok} $argv[9]", "ok|ok");
	ex.strict = 0;
}

static void t_strings_and_patterns(void) {
	struct parse_error pe;
	struct node *n =
	    parse_program(&ar, ": \"a $x\" b*", strlen(": \"a $x\" b*"), &pe);
	char *s;
	CHECK(expand_string(&ex, n->words->next, &s) == 0 &&
	          strcmp(s, "a a b") == 0,
	      "a quoted word expands to one string");
	struct strlist pats = {0};
	n = parse_program(&ar, ": *.c '*'.c $p {a,b}*",
	                  strlen(": *.c '*'.c $p {a,b}*"), &pe);
	for (struct word *w = n->words->next; w; w = w->next)
		expand_patterns(&ex, w, &pats);
	CHECK(pats.n == 5 && strcmp(pats.v[0], "*.c") == 0 &&
	          strcmp(pats.v[1], "\\*.c") == 0 &&
	          strcmp(pats.v[2], "\\*.c") == 0 && strcmp(pats.v[3], "a*") == 0,
	      "patterns keep quoted characters literal");
	CHECK(pattern_match(pats.v[0], "x.c") && !pattern_match(pats.v[1], "x.c") &&
	          pattern_match(pats.v[1], "*.c"),
	      "a pattern matches as written");
	sl_free(&pats);
}

static void t_scopes(void) {
	struct vars v;
	vars_init(&v);
	char *one[] = {"1"}, *two[] = {"2"}, *three[] = {"3"};
	var_set(&v, "n", one, 1, SCOPE_NEAREST);
	struct scope *saved = scope_push(&v, v.cur);
	var_set(&v, "n", two, 1, SCOPE_NEAREST);
	var_set(&v, "m", one, 1, SCOPE_NEAREST);
	CHECK(strcmp(var_find(&v, "n")->val.v[0], "2") == 0,
	      "n = v changes the nearest n outside the block");
	var_set(&v, "n", three, 1, SCOPE_LET);
	CHECK(strcmp(var_find(&v, "n")->val.v[0], "3") == 0,
	      "let n = v shadows it inside the block");
	scope_pop(&v, saved);
	CHECK(strcmp(var_find(&v, "n")->val.v[0], "2") == 0 &&
	          var_find(&v, "m") == NULL,
	      "after the block the outer n keeps the assignment, and m is gone");
	saved = scope_push(&v, v.global);
	CHECK(var_find(&v, "n") != NULL, "a function sees the session");
	scope_pop(&v, saved);
	CHECK(var_set(&v, "status", one, 1, SCOPE_NEAREST) < 0 &&
	          var_set(&v, "argv", one, 1, SCOPE_NEAREST) < 0 &&
	          var_set(&v, "1x", one, 1, SCOPE_NEAREST) < 0,
	      "status, argv and bad names cannot be assigned");
	char *env[] = {"HOME=/h", "PATH=/a:/b", "BAD-NAME=x", "NOEQ", NULL};
	vars_import(&v, env);
	char *list[] = {"x", "y"};
	var_set(&v, "L", list, 2, SCOPE_EXPORT);
	char **ev = vars_environ(&v);
	int home = 0, path = 0, l = 0, n = 0, count = 0;
	for (char **p = ev; *p; p++, count++) {
		home |= strcmp(*p, "HOME=/h") == 0;
		path |= strcmp(*p, "PATH=/a:/b") == 0;
		l |= strcmp(*p, "L=x y") == 0;
		n |= strncmp(*p, "n=", 2) == 0;
	}
	CHECK(home && path && l && !n && count == 3,
	      "the environment has the exported variables, lists joined by spaces");
	vars_environ_free(ev);
	CHECK(var_unset(&v, "n") == 0 && var_find(&v, "n") == NULL,
	      "unset removes a variable");
	vars_free(&v);
}

static void t_torture(void) {
	static const char alpha[] = "{},.$()*?[]'\"\\~ax1-:#%=+!@`/(h)";
	static const char safe[] = "{},.$*?[]~ax1-:#%=+!@/xyb2";
	static const char *arith[] = {"1",  "+", "-", "*", "/", "%",  "(",  ")",
	                              "<<", "?", ":", "n", "=", "++", "&&", ","};
	unsigned long seed = 99;
	int ok = 0, expanded = 0;
	for (int it = 0; it < 20000; it++) {
		char w[64];
		int n = 1 + (int)((seed = seed * 6364136223846793005UL + 1) >> 59);
		for (int i = 0; i < n; i++) {
			seed = seed * 6364136223846793005UL + 1442695040888963407UL;
			w[i] = (seed >> 60) % 5 ? safe[(seed >> 33) % (sizeof safe - 1)]
			                        : alpha[(seed >> 33) % (sizeof alpha - 1)];
		}
		w[n] = '\0';
		struct arena a;
		arena_init(&a);
		struct expand e2 = ex;
		e2.arena = &a;
		e2.ctx = &e2;
		char src[80];
		snprintf(src, sizeof src, ": %s", w);
		struct parse_error pe;
		struct node *nd = parse_program(&a, src, strlen(src), &pe);
		if (nd && nd->kind == NODE_CMD && nd->words) {
			struct strlist l = {0};
			expand_words(&e2, nd->words->next, 1, &l);
			sl_free(&l);
			expanded++;
		}
		char ex2[128] = "";
		for (int i = 0; i < 12; i++) {
			seed = seed * 6364136223846793005UL + 1442695040888963407UL;
			strcat(ex2, arith[(seed >> 33) % (sizeof arith / sizeof arith[0])]);
		}
		long v;
		arith_eval(&e2, ex2, &v);
		arena_free(&a);
		ok++;
	}
	printf("# %d of 20000 random words parsed and expanded\n", expanded);
	CHECK(ok == 20000 && expanded > 5000,
	      "random words and expressions expand without crashing");
}

int main(void) {
	arena_init(&ar);
	vars_init(&vars);
	setv("x", 2, "a", "b");
	setv("empty", 0);
	setv("e1", 1, "");
	setv("dirs", 2, "x", "y");
	setv("dri", 2, "a", "b");
	setv("f", 1, "archive.tar.gz");
	setv("files", 2, "a.c", "b.c");
	setv("p", 1, "*.c");
	setv("i", 1, "5");
	setv("one", 1, "1");
	setv("word", 1, "hello");
	setv("HOME", 1, "/home/u");
	ex.vars = &vars;
	ex.frame = &frame;
	ex.status = 3;
	ex.arena = &ar;
	ex.ops = &ops;
	ex.ctx = &ex;
	t_lists();
	t_params();
	t_positional();
	t_substitutions();
	t_tildes();
	t_arith();
	t_braces();
	t_globs();
	t_strict();
	t_strings_and_patterns();
	t_scopes();
	t_torture();
	vars_free(&vars);
	arena_free(&ar);
	return test_summary();
}
