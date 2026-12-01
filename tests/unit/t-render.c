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

static char raw[2048];

static int layered;

static const char *boxed(int width, size_t at, size_t total, size_t sel,
                         int *end_row) {
	static char out[2048];
	static const char *const menu[] = {"checkout\tSwitch", "cherry"};
	struct obuf o = {0};
	struct render_in in = {.prompt = "> ",
	                       .cont = "  ",
	                       .text = "git ch",
	                       .len = 6,
	                       .cur = 6,
	                       .width = width,
	                       .menu = menu,
	                       .nmenu = 2,
	                       .menu_sel = sel,
	                       .menu_at = at,
	                       .menu_total = total,
	                       .layers = layered};
	struct render_out ro;
	render(&o, &in, 0, &ro);
	*end_row = ro.end_row;
	snprintf(raw, sizeof raw, "%.*s", (int)o.n, o.s);
	size_t k = 0;
	const char *from = strstr(o.s, "\r\n");
	for (size_t i = from ? (size_t)(from - o.s) : o.n; i < o.n;) {
		if (o.s[i] == 0x1b && i + 1 < o.n && o.s[i + 1] == '[') {
			size_t j = i + 2;
			while (j < o.n && !(o.s[j] >= 0x40 && o.s[j] <= 0x7e))
				j++;
			if (j < o.n && o.s[j] == 'm') {
				i = j + 1;
				continue;
			}
		}
		if (k + 1 < sizeof out)
			out[k++] = o.s[i];
		i++;
	}
	out[k] = 0;
	ob_free(&o);
	return out;
}

#define LOW "\xe2\x96\x81"
#define HIGH "\xe2\x96\x94"
#define LEFT "\xe2\x96\x95"
#define RIGHT "\xe2\x96\x8f"
#define LOW6 LOW LOW LOW LOW LOW LOW
#define HIGH6 HIGH HIGH HIGH HIGH HIGH HIGH

static void t_hint(void) {
	struct obuf o = {0};
	struct render_in in = {.prompt = "> ",
	                       .cont = "  ",
	                       .text = "gi",
	                       .len = 2,
	                       .cur = 2,
	                       .width = 40,
	                       .hint = "t status"};
	struct render_out ro;
	render(&o, &in, 0, &ro);
	CHECK(o.s && strstr(o.s, "\x1b[0;37mt status\x1b[0m"),
	      "the suggestion is in the dim gray of the theme");
	ob_free(&o);
}

static void t_box(void) {
	int end;
	const char *got = boxed(40, 4, 0, 0, &end);
	CHECK(!strcmp(got, "\r\n\x1b[4C " LOW6 LOW6 LOW6 " \r\n\x1b[4C" LEFT
	                   " checkout  Switch " RIGHT "\r\n\x1b[4C" LEFT
	                   " cherry           " RIGHT
	                   "\r\n\x1b[4C " HIGH6 HIGH6 HIGH6 " \x1b[4A\r\x1b[8C") &&
	          end == 4,
	      "the menu is a box whose names start under the word");
	got = boxed(40, 4, 5, 1, &end);
	CHECK(strstr(got, " " HIGH6 HIGH6 " 2/5 " HIGH " ") != NULL,
	      "with more than it shows, the box says where the choice is");
	got = boxed(40, 4, 0, 0, &end);
	CHECK(strstr(raw, "\x1b[0;30;44m checkout  Switch ") &&
	          strstr(raw, "\x1b[0;40m cherry ") &&
	          strstr(raw, "\x1b[0;90m" LEFT "\x1b[0;40m"),
	      "the line hugs the background of the theme, the choice is blue");
	got = boxed(40, 4, 0, 1, &end);
	CHECK(strstr(raw, "checkout  \x1b[37mSwitch"),
	      "and the descriptions the dim gray");
	got = boxed(20, 4, 0, 0, &end);
	CHECK(strstr(got, "\r\n" LEFT " checkout  Swit\xe2\x80\xa6 " RIGHT) !=
	              NULL &&
	          !strstr(got, "\x1b[4C"),
	      "a box too wide moves left and cuts the descriptions");
	layered = 1;
	got = boxed(40, 4, 5, 1, &end);
	CHECK(strstr(raw, "\x1b[4C\x1b_frost layer 1 below; rect 0 0.50 20.00 "
	                  "3.00 radius 0.60 fill surface line border 1; rect "
	                  "0.50 2.00 19.00 1.00 radius 0.35 fill color4\x1b\\") &&
	          strstr(raw, "\x1b_frost layer 2 above; text 19.25 3.50 2/5 size "
	                      "0.50 color dim align right valign top\x1b\\") &&
	          !strstr(raw, LEFT) && end == 4,
	      "in frost the box is a layer, round, with a small count under it");
	CHECK(strstr(raw, "\x1b[0;30m  cherry ") != NULL,
	      "and the choice in dark letters over the blue of the layer");
	layered = 0;
}

int main(void) {
	t_torture();
	t_highlight();
	t_render();
	t_box();
	t_hint();
	return test_summary();
}
