#include "arena.c"
#include "highlight.c"
#include "keys.c"
#include "render.c"
#include "strops.c"
#include "test.h"
#include "vars.c"
#include "width.c"

static int fake_cmd(void *ctx, const char *name) {
	(void)ctx;
	static const char *const known[] = {"echo", "ls", "grep", "cat", "git"};
	for (size_t i = 0; i < sizeof known / sizeof known[0]; i++)
		if (strcmp(known[i], name) == 0)
			return 1;
	return 0;
}

static int fake_glob(void *ctx, const char *word) {
	(void)ctx;
	return !strstr(word, "zz");
}

static const struct hl_env env = {fake_cmd, fake_glob, NULL};

static void hl(const char *src, const char *want) {
	size_t n = strlen(src);
	unsigned char st[256];
	char got[257];
	highlight(src, n, &env, st);
	static const char letters[] = "PCKSVOME";
	for (size_t i = 0; i < n; i++)
		got[i] = letters[st[i]];
	got[n] = '\0';
	if (strcmp(got, want) == 0) {
		test_pass++;
		printf("ok - highlight %s\n", src);
	} else {
		test_fail++;
		printf("not ok - highlight %s\n#   got:  %s\n#   want: %s\n", src, got,
		       want);
	}
}

static void t_highlight(void) {
	hl("echo hi", "CCCCPPP");
	hl("nosuch x", "EEEEEEPP");
	hl("echo 'a b'", "CCCCPSSSSS");
	hl("echo \"$x y\"", "CCCCPSVVSSS");
	hl("echo 'open", "CCCCPEEEEE");
	hl("echo \"open $x", "CCCCPEEEEEEEE");
	hl("ls | grep x", "CCPOPCCCCPP");
	hl("ls&&nosuch", "CCOOEEEEEE");
	hl("a=1 ls", "VOPPCC");
	hl("x = a b", "VPOPPPP");
	hl("if ls { echo }", "KKPCCPOPCCCCPO");
	hl("} else { ls }", "EPKKKKPOPCCPO");
	hl("for f in *.c { }", "KKKPVPKKPPPPPOPO");
	hl("for i = 0; i < 3; i++ {", "KKKPVPPPPPPPPPPPPPPPPPE");
	hl("for i = 0; i < 3; i++ { }", "KKKPVPPPPPPPPPPPPPPPPPOPO");
	hl("ls *.zz", "CCPEEEE");
	hl("echo $(date) # c", "CCCCPVVVVVVVPMMM");
	hl("echo $(date", "CCCCPEEEEEE");
	hl("{ echo", "EPCCCC");
	hl("echo }", "CCCCPE");
	hl("cat < f > g 2>&1", "CCCPOPPPOPPPOOOO");
	hl("ls err>out", "CCPOOOOOOO");
	hl("fn greet who { }", "KKPCCCCCPVVVPOPO");
	hl("switch $x { case *.zz { } }", "KKKKKKPVVPOPKKKKPPPPPPOPOPO");
	hl("LANG=C ls", "VVVVOPPCC");
	hl("! grep x f", "OPCCCCPPPP");
	hl("echo a{b,c} $x[1]", "CCCCPPPPPPPPVVVVV");
	hl("sleep 1 &detach", "EEEEEPPPOOOOOOO");
	hl("export E = v", "KKKKKKPVPPPP");
	hl("f() { ls }", "COOPOPCCPO");
	hl("$cmd arg", "VVVVPPPP");
}

static void lay(const char *text, size_t cur, int width, const char *label,
                int crow, int ccol, int erow, int ecol) {
	struct obuf o = {0};
	struct render_in in = {.prompt = "> ",
	                       .cont = "  ",
	                       .text = text,
	                       .len = strlen(text),
	                       .cur = cur,
	                       .width = width};
	struct render_out ro;
	render(&o, &in, 0, &ro);
	int ok = ro.cur_row == crow && ro.cur_col == ccol && ro.end_row == erow &&
	         ro.end_col == ecol;
	if (ok) {
		test_pass++;
		printf("ok - layout %s\n", label);
	} else {
		test_fail++;
		printf("not ok - layout %s: cursor %d,%d end %d,%d\n", label,
		       ro.cur_row, ro.cur_col, ro.end_row, ro.end_col);
	}
	ob_free(&o);
}

static void t_render(void) {
	lay("abc", 3, 10, "short line", 0, 5, 0, 5);
	lay("abc", 1, 10, "cursor inside", 0, 3, 0, 5);
	lay("abcdefgh", 8, 10, "line exactly as wide", 1, 0, 1, 0);
	lay("abcdefghij", 0, 10, "wrapped line, cursor at start", 0, 2, 1, 2);
	lay("abcdefghij", 9, 10, "wrapped line, cursor wrapped", 1, 1, 1, 2);
	lay("日本語日本", 12, 10, "wide chars wrap whole", 1, 0, 1, 2);
	lay("日本語日本語", 18, 11, "a wide char does not split", 1, 4, 1, 4);
	lay("a\nbc", 4, 10, "two lines", 1, 4, 1, 4);
	lay("a\nbc", 1, 10, "cursor on the newline", 0, 3, 1, 4);
	lay("a\tb", 3, 20, "tabs go to the next stop", 0, 9, 0, 9);
	lay("a\x01", 2, 10, "control chars show as ^X", 0, 5, 0, 5);
	lay("éa", 2, 10, "two byte chars are one column", 0, 3, 0, 4);
	lay("e\xcc\x81x", 3, 10, "combining marks take no column", 0, 3, 0, 4);
	struct obuf o = {0};
	unsigned char st[3] = {ST_CMD, ST_CMD, ST_ERROR};
	struct render_in in = {.prompt = "> ",
	                       .cont = "  ",
	                       .text = "abc",
	                       .len = 3,
	                       .st = st,
	                       .sel_a = 1,
	                       .sel_b = 2,
	                       .cur = 3,
	                       .width = 20};
	struct render_out ro;
	render(&o, &in, 2, &ro);
	CHECK(strncmp(o.s, "\r\x1b[2A\x1b[J> ", 10) == 0,
	      "a redraw goes back up to the prompt and clears");
	CHECK(strstr(o.s, "\x1b[0;1;7mb") && strstr(o.s, "\x1b[0;31mc"),
	      "styles and the selection are painted");
	ob_free(&o);
	CHECK(text_width("\x1b[1m> \x1b]133;A\a") == 2,
	      "escapes in the prompt take no columns");
}

static unsigned long rnd_state = 88172645463325252UL;

static unsigned long rnd(void) {
	rnd_state ^= rnd_state << 13;
	rnd_state ^= rnd_state >> 7;
	rnd_state ^= rnd_state << 17;
	return rnd_state;
}

static void t_torture(void) {
	static const char *const pieces[] = {
	    "echo", " ",  "ls",  "|",  "&&",   "&",    ";",        "\n",
	    "'",    "\"", "$",   "$(", ")",    "${",   "}",        "{",
	    "(",    "`",  "#",   ">",  "<<",   "2>&1", "err>out",  "*",
	    "?",    "[",  "for", "in", "fn",   "if",   "else",     "x",
	    "=",    "\\", "日",  "\t", "\x01", "é",    "\xcc\x81", "\xff"};
	int bad = 0;
	for (int round = 0; round < 2000 && !bad; round++) {
		char text[512];
		size_t n = 0;
		int parts = (int)(rnd() % 30);
		for (int k = 0; k < parts; k++) {
			const char *p = pieces[rnd() % (sizeof pieces / sizeof pieces[0])];
			size_t len = strlen(p);
			if (n + len >= sizeof text)
				break;
			memcpy(text + n, p, len);
			n += len;
		}
		text[n] = '\0';
		unsigned char st[512];
		highlight(text, n, &env, st);
		for (size_t i = 0; i < n; i++)
			if (st[i] > ST_ERROR)
				bad = 1;
		struct obuf o = {0};
		struct render_in in = {.prompt = "> ",
		                       .cont = "  ",
		                       .text = text,
		                       .len = n,
		                       .st = st,
		                       .sel_b = n / 2,
		                       .cur = rnd() % (n + 1),
		                       .width = (int)(rnd() % 30) + 2};
		struct render_out ro;
		render(&o, &in, (int)(rnd() % 3), &ro);
		if (ro.cur_row > ro.end_row + 1 || ro.cur_col < 0)
			bad = 1;
		ob_free(&o);
	}
	CHECK(!bad, "2000 random lines highlight and render");
}

int main(void) {
	t_torture();
	t_highlight();
	t_render();
	return test_summary();
}
