#include "arena.c"
#include "strops.c"
#include "test.h"
#include "vars.c"

static const char *stdin_text;

static int fake_lines(void *ctx, struct strlist *out) {
	(void)ctx;
	const char *p = stdin_text;
	while (p && *p) {
		const char *nl = strchr(p, '\n');
		size_t n = nl ? (size_t)(nl - p) : strlen(p);
		sl_push(out, p, n);
		p += n + (nl ? 1 : 0);
	}
	return 0;
}

static void str(const char *args, const char *in, const char *want,
                int want_st) {
	char buf[512];
	snprintf(buf, sizeof buf, "string %s", args);
	char *argv[32];
	int argc = 0;
	for (char *t = strtok(buf, " "); t && argc < 31; t = strtok(NULL, " "))
		argv[argc++] = strcmp(t, "_") == 0 ? "" : t;
	argv[argc] = NULL;
	stdin_text = in;
	struct strlist out = {0};
	char err[256];
	int st = str_string(argc, argv, fake_lines, NULL, &out, err, sizeof err);
	char got[1024] = "";
	for (size_t i = 0; i < out.n; i++) {
		if (i)
			strcat(got, "|");
		strncat(got, out.v[i], sizeof got - strlen(got) - 2);
	}
	sl_free(&out);
	if (st == want_st && strcmp(got, want) == 0) {
		test_pass++;
		printf("ok - string %s\n", args);
	} else {
		test_fail++;
		printf("not ok - string %s\n#   got:  %d [%s] %s\n#   want: %d [%s]\n",
		       args, st, got, err, want_st, want);
	}
}

static void t_string(void) {
	str("length abc ñu _", NULL, "3|2|0", 0);
	str("upper aBc", NULL, "ABC", 0);
	str("lower ABC", NULL, "abc", 0);
	str("upper", "one\ntwo\n", "ONE|TWO", 0);
	str("trim", "  a b  \n\tc\t", "a b|c", 0);
	str("trim -l --  x", NULL, "x", 0);
	str("trim -c x xxaxx", NULL, "a", 0);
	str("trim -r -c x xxaxx", NULL, "xxa", 0);
	str("join , a b c", NULL, "a,b,c", 0);
	str("join ,", NULL, "", 0);
	str("split , a,b,,c", NULL, "a|b||c", 0);
	str("split -m 1 , a,b,c", NULL, "a|b,c", 0);
	str("split -m 1 -r , a,b,c", NULL, "a,b|c", 0);
	str("split -r , a,b,c", NULL, "a|b|c", 0);
	str("split _ añb", NULL, "a|ñ|b", 0);
	str("split ::", "x::y\n", "x|y", 0);
	str("replace .c .o a.c b.c.c", NULL, "a.o|b.o.c", 0);
	str("replace -a .c .o b.c.c", NULL, "b.o.o", 0);
	str("replace x y abc", NULL, "abc", 0);
	str("replace -r ^(.)(.) \\2\\1 abc", NULL, "bac", 0);
	str("replace -r -a [0-9] # a1b22", NULL, "a#b##", 0);
	str("replace -r -a x* - abc", NULL, "-a-b-c-", 0);
	str("match *.c a.c b.h c.c", NULL, "a.c|c.c", 0);
	str("match -v *.c a.c b.h", NULL, "b.h", 0);
	str("match *.z a.c", NULL, "", 1);
	str("match -q *.c a.c", NULL, "", 0);
	str("match -r ^v[0-9]+$ v12 v1a", NULL, "v12", 0);
	str("sub -s 2 -l 2 abcde", NULL, "bc", 0);
	str("sub -s -2 abcde", NULL, "de", 0);
	str("sub -l 1 ñab", NULL, "ñ", 0);
	str("sub -s 9 abc", NULL, "", 0);
	str("repeat -n 3 ab", NULL, "ababab", 0);
	str("repeat -n 0 ab", NULL, "", 0);
	str("", NULL, "", 2);
	str("nope a", NULL, "", 2);
	str("join", NULL, "", 2);
	str("replace a", NULL, "", 2);
	str("length -z a", NULL, "", 2);
	str("split -m", NULL, "", 2);
	str("sub -s 0 a", NULL, "", 2);
	str("repeat a", NULL, "", 2);
	str("repeat -n 99999999 abc", NULL, "", 2);
	str("match -r ( a", NULL, "", 2);
}

static void unesc(const char *in, const char *want, int want_stop) {
	struct obuf b = {0};
	int stop = str_unescape(&b, in);
	int ok = stop == want_stop && strcmp(b.s ? b.s : "", want) == 0;
	CHECK(ok, in);
	ob_free(&b);
}

static void clean(const char *in, const char *want) {
	char *got = str_path_clean(in);
	if (strcmp(got, want) == 0) {
		test_pass++;
		printf("ok - clean %s\n", in);
	} else {
		test_fail++;
		printf("not ok - clean %s: got %s, want %s\n", in, got, want);
	}
	free(got);
}

int main(void) {
	t_string();
	unesc("a\\tb\\n", "a\tb\n", 0);
	unesc("a\\cb", "a", 1);
	unesc("\\0101\\x41\\x4a\\e", "AAJ\033", 0);
	unesc("\\q\\", "\\q\\", 0);
	clean("/a/b/../c/./d//", "/a/c/d");
	clean("/..", "/");
	clean("/", "/");
	clean("/a/..", "/");
	clean("//x/../../y", "/y");
	return test_summary();
}
