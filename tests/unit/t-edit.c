#include "arena.c"
#include "complete.c"
#include "edit.c"
#include "history.c"
#include "keys.c"
#include "parse.c"
#include "strops.c"
#include "test.h"
#include "vars.c"

static struct edit ed;
static char *hist[] = {"echo one", "ls -l"};
static char *shared[] = {"git status", "make check all", "git commit -m x"};

static int comp(void *ctx, const char *s, size_t n) {
	(void)ctx;
	struct arena a;
	arena_init(&a);
	struct parse_error pe;
	struct node *nd = parse_program(&a, s, n, &pe);
	arena_free(&a);
	return nd || !pe.incomplete;
}

static void fk_commands(void *ctx, const char *prefix, struct cands *out) {
	(void)ctx;
	static const char *const names[] = {"git", "grep"};
	for (size_t i = 0; i < 2; i++)
		if (!strncmp(names[i], prefix, strlen(prefix)))
			cands_add(out, names[i], strlen(names[i]), NULL, 0);
}

static void fk_files(void *ctx, const char *dir, const char *prefix, int which,
                     struct cands *out) {
	(void)ctx, (void)which;
	static const char *const names[] = {"src", "my file"};
	for (size_t i = 0; i < 2 && !*dir; i++)
		if (!strncmp(names[i], prefix, strlen(prefix)))
			cands_add(out, names[i], strlen(names[i]), NULL, i == 0);
}

static void fk_vars(void *ctx, const char *prefix, struct cands *out) {
	(void)ctx;
	if (!strncmp("HOME", prefix, strlen(prefix)))
		cands_add(out, "HOME", 4, NULL, 0);
}

static const struct comp_env fake_comp = {
    .commands = fk_commands, .variables = fk_vars, .files = fk_files};

static const char *fk_abbr(void *ctx, const char *word) {
	(void)ctx;
	if (!strcmp(word, "gco"))
		return "git checkout";
	if (!strcmp(word, "ll"))
		return "ls -l";
	return NULL;
}

static size_t fk_candidates(void *ctx, const char *s, size_t cur,
                            struct cands *out, size_t *start) {
	(void)ctx;
	return complete(s, cur, &fake_comp, out, start);
}

static const struct edit_env env = {.complete = comp,
                                    .hist = hist,
                                    .nhist = 2,
                                    .all = shared,
                                    .nall = 3,
                                    .candidates = fk_candidates,
                                    .abbr = fk_abbr};

static const struct {
	const char *name;
	uint32_t code;
} names[] = {
    {"Esc", KEY_ESC},    {"CR", KEY_ENTER},  {"BS", KEY_BACKSPACE},
    {"Del", KEY_DELETE}, {"Left", KEY_LEFT}, {"Right", KEY_RIGHT},
    {"Up", KEY_UP},      {"Down", KEY_DOWN}, {"Home", KEY_HOME},
    {"End", KEY_END},    {"Tab", KEY_TAB},
};

static int searched;

static int feed(const char *seq, int *last) {
	*last = EDIT_NONE;
	const char *p = seq;
	char tok[64];
	while (*p) {
		struct key k;
		memset(&k, 0, sizeof k);
		if (*p == '<' && p[1] && strchr(p, '>')) {
			const char *end = strchr(p, '>');
			size_t n = (size_t)(end - p - 1);
			memcpy(tok, p + 1, n);
			tok[n] = '\0';
			p = end + 1;
			char *t = tok;
			while (t[1] == '-') {
				k.mods |= t[0] == 'C'   ? MOD_CTRL
				          : t[0] == 'A' ? MOD_ALT
				                        : MOD_SHIFT;
				t += 2;
			}
			if (strncmp(t, "Paste:", 6) == 0) {
				k.code = KEY_PASTE;
				k.text = t + 6;
				k.len = strlen(t + 6);
				for (char *q = t + 6; *q; q++)
					if (*q == '~')
						*q = '\r';
			} else if (!t[1]) {
				k.code = (unsigned char)t[0];
			} else {
				for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
					if (strcmp(names[i].name, t) == 0)
						k.code = names[i].code;
				if (!k.code)
					return -1;
			}
		} else {
			size_t len = utf8_decode(p, strlen(p), &k.code);
			p += len;
		}
		int r = edit_key(&ed, &k, &env);
		if (r == EDIT_SEARCH)
			searched = 1;
		else if (r != EDIT_NONE)
			*last = r;
	}
	return 0;
}

static void state(const char *s, char mode) {
	edit_reset(&ed);
	const char *bar = strchr(s, '|');
	size_t at = bar ? (size_t)(bar - s) : strlen(s);
	ob_addn(&ed.buf, s, at);
	if (bar)
		ob_adds(&ed.buf, bar + 1);
	ed.cur = at;
	ed.mode = mode == 'n' ? EDIT_NORMAL : EDIT_INSERT;
}

static void show(char *out, size_t n) {
	snprintf(out, n, "%.*s|%s %c", (int)ed.cur, ed.buf.s, ed.buf.s + ed.cur,
	         ed.mode == EDIT_INSERT   ? 'i'
	         : ed.mode == EDIT_NORMAL ? 'n'
	                                  : 'v');
}

static void row(const char *before, char mode, const char *seq,
                const char *after, char amode, int action) {
	state(before, mode);
	int last;
	int bad = feed(seq, &last);
	char got[512], want[512];
	show(got, sizeof got);
	snprintf(want, sizeof want, "%s %c", after, amode);
	int ok = !bad && strcmp(got, want) == 0 && last == action;
	char name[600];
	snprintf(name, sizeof name, "[%s] %c %s", before, mode, seq);
	for (char *q = name; *q; q++)
		if (*q == '\n')
			*q = '/';
	if (ok) {
		test_pass++;
		printf("ok - %s\n", name);
	} else {
		test_fail++;
		for (char *q = got; *q; q++)
			if (*q == '\n')
				*q = '/';
		for (char *q = want; *q; q++)
			if (*q == '\n')
				*q = '/';
		printf("not ok - %s\n#   got:  [%s] action %d\n#   want: [%s] action "
		       "%d\n",
		       name, got, last, want, action);
	}
}

static void r(const char *before, char mode, const char *seq, const char *after,
              char amode) {
	row(before, mode, seq, after, amode, EDIT_NONE);
}

static void t_insert(void) {
	r("|", 'i', "abc", "abc|", 'i');
	r("ab|c", 'i', "<BS>", "a|c", 'i');
	r("a|bc", 'i', "<Del>", "a|c", 'i');
	r("echo foo bar|", 'i', "<C-w>", "echo foo |", 'i');
	r("echo foo|", 'i', "<C-u>", "|", 'i');
	r("ab|", 'i', "<Left>x", "ax|b", 'i');
	r("abc|", 'i', "<Home>x", "x|abc", 'i');
	r("|abc", 'i', "<End>x", "abcx|", 'i');
	r("ñandú|", 'i', "<BS><BS>", "ñan|", 'i');
	r("ñ|a", 'i', "<Left><Right>", "ñ|a", 'i');
	r("echo one two|", 'i', "<C-Left><C-Left>x", "echo x|one two", 'i');
	r("for i in 1 2 {|", 'i', "<CR>", "for i in 1 2 {\n|", 'i');
	r("echo 'a|", 'i', "<CR>", "echo 'a\n|", 'i');
	r("echo hi|", 'i', "<A-CR>", "echo hi\n|", 'i');
	row("echo hi|", 'i', "<CR>", "echo hi|", 'i', EDIT_ACCEPT);
	row("for i in 1 2 {|", 'i', "<CR>echo $i<CR>}<CR>",
	    "for i in 1 2 {\necho $i\n}|", 'i', EDIT_ACCEPT);
	row("|", 'i', "<C-d>", "|", 'i', EDIT_EOF);
	r("a|", 'i', "<C-d>", "a|", 'i');
	row("abc|", 'i', "<C-c>", "abc|", 'i', EDIT_CANCEL);
	r("|", 'i', "<Paste:a~b~\nc~~>", "a\nb\nc\n\n|", 'i');
	r("abc|", 'i', "<Esc>", "ab|c", 'n');
	r("|abc", 'i', "<Esc>", "|abc", 'n');
	r("|", 'i', "<Up>", "ls -l|", 'i');
	r("|", 'i', "<Up><Up>", "echo one|", 'i');
	r("|", 'i', "<Up><Up><Up>", "echo one|", 'i');
	r("draft|", 'i', "<Up><Down>", "draft|", 'i');
	r("|", 'i', "<Up><Up><Down>", "ls -l|", 'i');
	r("abc\nd|", 'i', "<Up>", "a|bc\nd", 'i');
	r("a\nbc|", 'i', "<Up>", "a|\nbc", 'i');
	r("a|bc\nd", 'i', "<Down>", "abc\nd|", 'i');
}

static void t_motions(void) {
	r("echo |foo bar", 'n', "w", "echo foo |bar", 'n');
	r("echo foo |bar", 'n', "b", "echo |foo bar", 'n');
	r("|echo foo", 'n', "e", "ech|o foo", 'n');
	r("|a.b c", 'n', "w", "a|.b c", 'n');
	r("|a.b c", 'n', "W", "a.b |c", 'n');
	r("|echo foo bar", 'n', "$", "echo foo ba|r", 'n');
	r("echo foo |bar", 'n', "0", "|echo foo bar", 'n');
	r("  echo f|oo", 'n', "H", "  |echo foo", 'n');
	r("  |echo foo", 'n', "L", "  echo fo|o", 'n');
	r("  echo f|oo", 'n', "^", "  |echo foo", 'n');
	r("|echo foo bar", 'n', "fo", "ech|o foo bar", 'n');
	r("|echo foo bar", 'n', "fo;", "echo f|oo bar", 'n');
	r("|echo foo bar", 'n', "fo;,", "ech|o foo bar", 'n');
	r("|echo foo bar", 'n', "2fo", "echo f|oo bar", 'n');
	r("|echo foo bar", 'n', "tb", "echo foo| bar", 'n');
	r("echo foo |bar", 'n', "Fe", "|echo foo bar", 'n');
	r("echo foo |bar", 'n', "Te", "e|cho foo bar", 'n');
	r("|a(b)c", 'n', "%", "a(b|)c", 'n');
	r("a(b|)c", 'n', "%", "a|(b)c", 'n');
	r("|abc", 'n', "3l", "ab|c", 'n');
	r("|abc", 'n', "9l", "ab|c", 'n');
	r("ab|c", 'n', "h<Left>", "|abc", 'n');
	r("a\nb\n|c", 'n', "gg", "|a\nb\nc", 'n');
	r("|a\nb\nc", 'n', "G", "a\nb\n|c", 'n');
	r("abc\n|d", 'n', "k", "|abc\nd", 'n');
	r("ab|c\nd\nxyz", 'n', "jj", "abc\nd\nxy|z", 'n');
	r("|", 'n', "k", "ls -|l", 'n');
	r(" |", 'n', "?", " |", 'n');
}

static void t_operators(void) {
	r("|echo foo", 'n', "dw", "|foo", 'n');
	r("echo |foo bar", 'n', "cw", "echo | bar", 'i');
	r("echo |foo bar", 'n', "ciw", "echo | bar", 'i');
	r("echo |foo bar", 'n', "daw", "echo |bar", 'n');
	r("echo |foo", 'n', "daw", "ech|o", 'n');
	r("echo \"a |b c\" d", 'n', "ci\"", "echo \"|\" d", 'i');
	r("echo \"a |b c\" d", 'n', "da\"", "echo | d", 'n');
	r("f(a, |b)", 'n', "di(", "f(|)", 'n');
	r("f(a, |b)", 'n', "da(", "|f", 'n');
	r("x{a{b|}c}", 'n', "diB", "x{a{|}c}", 'n');
	r("echo fo|o", 'n', "x", "echo f|o", 'n');
	r("|a b c", 'n', "3x", "| c", 'n');
	r("abc|d", 'n', "X", "ab|d", 'n');
	r("echo |foo", 'n', "D", "echo| ", 'n');
	r("ab|cd", 'n', "C", "ab|", 'i');
	r("ab|cd", 'n', "s", "ab|d", 'i');
	r("ab|cd", 'n', "cc", "|", 'i');
	r("ab|cd", 'n', "S", "|", 'i');
	r("|a b c", 'n', "2dw", "|c", 'n');
	r("|a b c", 'n', "d2w", "|c", 'n');
	r("|echo foo bar", 'n', "dtb", "|bar", 'n');
	r("echo foo b|ar", 'n', "dF ", "echo foo|ar", 'n');
	r("echo |foo", 'n', "d$", "echo| ", 'n');
	r("|abc", 'n', "d<Esc>x", "|bc", 'n');
	r("|abc", 'n', "~~", "AB|c", 'n');
	r("|abc", 'n', "rX", "|Xbc", 'n');
	r("|abc", 'n', "2rX", "X|Xc", 'n');
	r("a|bc", 'n', "ylxp", "ac|b", 'n');
	r("a|bc", 'n', " xl", "a|c", 'n');
	r("a|bc", 'n', " xlp", "ac|b", 'n');
	r("a|bc", 'n', " xxp", "\n|abc", 'n');
	r("a|bc", 'n', "yyp", "abc\n|abc", 'n');
	r("a|bc", 'n', "yyP", "|abc\nabc", 'n');
	r("a|bc", 'n', "dd", "|", 'n');
	r("a\n|b\nc", 'n', "dd", "a\n|c", 'n');
	r("a\nb\n|c", 'n', "dd", "a\n|b", 'n');
	r("|a\nb\nc", 'n', "dj", "|c", 'n');
	r("a\n|b\nc", 'n', "ddu", "a\n|b\nc", 'n');
	r("a\n|b\nc", 'n', "ddu<C-r>", "a\n|c", 'n');
	r("|abc def", 'n', "Yp", "aabc de|fbc def", 'n');
	r("echo |foo", 'n', "yiwP", "echo fo|ofoo", 'n');
	r("|echo", 'n', "A x<Esc>", "echo |x", 'n');
	r("|echo", 'n', "I- <Esc>", "-| echo", 'n');
	r("|echo", 'n', "ax<Esc>", "e|xcho", 'n');
	r("|echo", 'n', "ox<Esc>", "echo\n|x", 'n');
	r("|echo", 'n', "Ox<Esc>", "|x\necho", 'n');
	r("|echo", 'n', "ix<Esc>ix<Esc>uu", "|echo", 'n');
	row("echo |hi", 'n', "<CR>", "echo |hi", 'n', EDIT_ACCEPT);
	row("ec|ho hi", 'n', "<C-c>", "ec|ho hi", 'n', EDIT_CANCEL);
	row("sudo |ls", 'n', "?", "sudo |ls", 'n', EDIT_HELP);
	row("LANG=C so|rt f | grep x", 'n', "?", "LANG=C so|rt f | grep x", 'n',
	    EDIT_HELP);
	r("|", 'n', "<Paste:ab>", "ab|", 'i');
}

static void t_visual(void) {
	r("|abc def", 'n', "vex", "| def", 'n');
	r("|abc def", 'n', "vey$p", "abc defab|c", 'n');
	r("abc |def", 'n', "yiw0viwp", "de|f def", 'n');
	r("abc |def", 'n', "yiw0viwpwviwp", "def de|f", 'n');
	r("|abc", 'n', "vlU", "|ABc", 'n');
	r("a\n|b\nc", 'n', "Vd", "a\n|c", 'n');
	r("|a\nb\nc", 'n', "Vjd", "|c", 'n');
	r("|abc def", 'n', "viw xP", "ab|c def", 'n');
	r("|abc def", 'n', "vec", "| def", 'i');
	r("ab|c", 'n', "vhoh", "a|bc", 'v');
	r("|abc", 'n', "v<Esc>", "|abc", 'n');
}

static void t_history(void) {
	searched = 0;
	r("|", 'i', "<C-r>ls<CR>", "ls -l|", 'i');
	CHECK(searched, "Ctrl+R asks for the shared history to be read again");
	r("|", 'i', "<C-r>git<CR>", "git commit -m x|", 'i');
	r("|", 'i', "<C-r>git<C-j><CR>", "git status|", 'i');
	r("|", 'i', "<C-r>git<C-j><C-k><CR>", "git commit -m x|", 'i');
	r("|", 'i', "<C-r>git<Down><Down><Down><CR>", "git status|", 'i');
	r("dr|aft", 'i', "<C-r>git<Esc>", "dr|aft", 'i');
	r("dr|aft", 'i', "<C-r>git<C-c>", "dr|aft", 'i');
	r("draft|", 'i', "<C-r><BS><BS><BS><BS><BS>mak<CR>", "make check all|",
	  'i');
	r("|abc", 'n', "/<CR>", "|abc", 'n');
	r("|", 'n', "/sta<Tab>", "git status|", 'i');
	r("|", 'i', "<C-r>git com<C-w>sta<CR>", "git status|", 'i');
	r("git c|", 'i', "<C-l>", "git commit -m x|", 'i');
	r("make |", 'i', "<A-l>", "make check|", 'i');
	r("make |", 'i', "<A-l><A-l>", "make check all|", 'i');
	r("git c|", 'i', "<Right>", "git commit -m x|", 'i');
	r("git c|", 'i', "<End>", "git commit -m x|", 'i');
	r("g|it c", 'i', "<C-l>", "g|it c", 'i');
	r("ech|", 'i', "<C-l>", "echo one|", 'i');
	r("zzz|", 'i', "<C-l>", "zzz|", 'i');
	r("|", 'i', "!! ", "ls -l |", 'i');
	r("|", 'i', "sudo !!<CR>", "sudo ls -l|", 'i');
	row("|", 'i', "sudo !!<CR><CR>", "sudo ls -l|", 'i', EDIT_ACCEPT);
	r("|", 'i', "echo !$<CR>", "echo -l|", 'i');
	r("|", 'i', "!ec ", "echo one |", 'i');
	r("|", 'i', "!git ", "git commit -m x |", 'i');
	row("|", 'i', "[ ! -f x ]<CR>", "[ ! -f x ]|", 'i', EDIT_ACCEPT);
	row("|", 'i', "echo '!!'<CR>", "echo '!!'|", 'i', EDIT_ACCEPT);
	row("|", 'i', "test a != b<CR>", "test a != b|", 'i', EDIT_ACCEPT);
	r("|", 'i', "echo a!b ", "echo a!b |", 'i');
	r("|", 'i', "!! <Esc>u", "|", 'n');
}

static void t_menu(void) {
	r("gi|", 'i', "<Tab>", "git |", 'i');
	r("g|", 'i', "<Tab>", "g|", 'i');
	CHECK(ed.menu && ed.cands.n == 2, "an ambiguous Tab opens the menu");
	r("g|", 'i', "<Tab><Tab>", "git |", 'i');
	r("g|", 'i', "<Tab><C-j><Tab>", "grep |", 'i');
	r("g|", 'i', "<Tab><C-j><C-j><CR>", "git |", 'i');
	r("g|", 'i', "<Tab><C-k><CR>", "grep |", 'i');
	r("g|", 'i', "<Tab><Down><CR>", "grep |", 'i');
	r("g|", 'i', "<Tab><Esc>", "g|", 'i');
	CHECK(!ed.menu, "Esc closes the menu and stays writing");
	r("g|", 'i', "<Tab>r", "gr|", 'i');
	CHECK(ed.menu && ed.cands.n == 1, "typing filters the open menu");
	r("g|", 'i', "<Tab>r<Tab>", "grep |", 'i');
	r("g|", 'i', "<Tab>x", "gx|", 'i');
	CHECK(!ed.menu, "a menu with nothing left closes");
	r("g|", 'i', "<Tab><BS>", "|", 'i');
	CHECK(ed.menu && ed.cands.n == 2, "Backspace filters too");
	r("ls s|", 'i', "<Tab>", "ls src/|", 'i');
	r("ls m|", 'i', "<Tab>", "ls my\\ file |", 'i');
	r("echo $HO|", 'i', "<Tab>", "echo $HOME |", 'i');
	r("|", 'i', "<C- >", "|", 'i');
	CHECK(ed.menu && ed.cands.n == 2, "Ctrl+Space opens the menu");
	r("gi|", 'i', "<C- >", "gi|", 'i');
	CHECK(ed.menu && ed.cands.n == 1, "Ctrl+Space shows even one choice");
	r("gi| x", 'i', "<Tab>", "git| x", 'i');
	r("gi|x", 'i', "<Tab>", "git |x", 'i');
	r("g|", 'i', "<Tab><Tab><Esc>u", "|g", 'n');
	r("zz|", 'i', "<Tab>", "zz|", 'i');
}

static void t_abbr(void) {
	r("|", 'i', "gco ", "git checkout |", 'i');
	r("|", 'i', "gco x", "git checkout x|", 'i');
	r("|", 'i', "gco<CR>", "git checkout|", 'i');
	row("|", 'i', "gco<CR><CR>", "git checkout|", 'i', EDIT_ACCEPT);
	r("|", 'i', "a | ll ", "a | ls -l |", 'i');
	r("|", 'i', "if ll ", "if ls -l |", 'i');
	r("|", 'i', "x gco ", "x gco |", 'i');
	r("|", 'i', "'gco' ", "'gco' |", 'i');
	r("|", 'i', "gcox ", "gcox |", 'i');
	r("|", 'i', "sudo gco ", "sudo gco |", 'i');
	r("|", 'i', "gco <Esc>u", "|", 'n');
}

static void t_keys(void) {
	struct key k;
	size_t n;
	n = key_decode("\x1b[A", 3, 0, &k);
	CHECK(n == 3 && k.code == KEY_UP && !k.mods, "classic up arrow");
	n = key_decode("\x1b[1;5C", 6, 0, &k);
	CHECK(n == 6 && k.code == KEY_RIGHT && k.mods == MOD_CTRL,
	      "ctrl right arrow");
	n = key_decode("\x1bOH", 3, 0, &k);
	CHECK(n == 3 && k.code == KEY_HOME, "SS3 home");
	n = key_decode("\x1b[3~", 4, 0, &k);
	CHECK(n == 4 && k.code == KEY_DELETE, "delete");
	n = key_decode("\x1b[27u", 5, 0, &k);
	CHECK(n == 5 && k.code == KEY_ESC, "kitty escape");
	n = key_decode("\x1b[99;5u", 7, 0, &k);
	CHECK(n == 7 && k.code == 'c' && k.mods == MOD_CTRL, "kitty ctrl+c");
	n = key_decode("\x1b[108;3u", 8, 0, &k);
	CHECK(n == 8 && k.code == 'l' && k.mods == MOD_ALT, "kitty alt+l");
	n = key_decode("\x1b[13;2u", 7, 0, &k);
	CHECK(n == 7 && k.code == KEY_ENTER && k.mods == MOD_SHIFT,
	      "kitty shift+enter");
	n = key_decode("\x1b[97;5:3u", 9, 0, &k);
	CHECK(n == 9 && k.code == KEY_NONE, "kitty release events are dropped");
	n = key_decode("\x1b", 1, 0, &k);
	CHECK(n == 0, "a lone escape waits for more");
	n = key_decode("\x1b", 1, 1, &k);
	CHECK(n == 1 && k.code == KEY_ESC, "after the wait it is escape");
	n = key_decode("\x1bl", 2, 0, &k);
	CHECK(n == 2 && k.code == 'l' && k.mods == MOD_ALT, "classic alt+l");
	n = key_decode("\x1b\r", 2, 0, &k);
	CHECK(n == 2 && k.code == KEY_ENTER && k.mods == MOD_ALT,
	      "classic alt+enter");
	n = key_decode("\x03", 1, 0, &k);
	CHECK(n == 1 && k.code == 'c' && k.mods == MOD_CTRL, "classic ctrl+c");
	n = key_decode("\n", 1, 0, &k);
	CHECK(n == 1 && k.code == 'j' && k.mods == MOD_CTRL, "newline is ctrl+j");
	n = key_decode("\r", 1, 0, &k);
	CHECK(n == 1 && k.code == KEY_ENTER, "carriage return is enter");
	n = key_decode("\x7f", 1, 0, &k);
	CHECK(n == 1 && k.code == KEY_BACKSPACE, "backspace");
	n = key_decode("\xc3\xb1", 2, 0, &k);
	CHECK(n == 2 && k.code == 0xf1, "two byte utf-8");
	n = key_decode("\xc3", 1, 0, &k);
	CHECK(n == 0, "a cut utf-8 waits");
	n = key_decode("\x1b[200~a\nb\x1b[201~x", 16, 0, &k);
	CHECK(n == 15 && k.code == KEY_PASTE && k.len == 3 &&
	          memcmp(k.text, "a\nb", 3) == 0,
	      "bracketed paste");
	n = key_decode("\x1b[200~abc", 9, 0, &k);
	CHECK(n == 0, "a paste waits for its end");
	n = key_decode("\x1b[?1u", 5, 0, &k);
	CHECK(n == 5 && k.code == KEY_UNKNOWN, "terminal replies are skipped");
	n = key_decode("\x1b[", 2, 0, &k);
	CHECK(n == 0, "a cut sequence waits");
	n = key_decode("\x1b[Z", 3, 0, &k);
	CHECK(n == 3 && k.code == KEY_TAB && k.mods == MOD_SHIFT, "shift+tab");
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
	    "a",       "b",     " ",      "(",           ")",        "\"",
	    "'",       "{",     "}",      "ñ",           "日",       "\n",
	    "x",       "0",     "2",      "3",           "d",        "c",
	    "y",       "w",     "b",      "e",           "W",        "f",
	    "t",       "F",     "T",      "i",           "a",        "I",
	    "A",       "o",     "O",      "p",           "P",        "u",
	    "v",       "V",     "%",      ";",           ",",        "~",
	    "r",       "x",     "X",      "D",           "C",        "Y",
	    "s",       "S",     "h",      "j",           "k",        "l",
	    "H",       "L",     "$",      "^",           "G",        "g",
	    "?",       "$",     "<Esc>",  "<BS>",        "<Del>",    "<Left>",
	    "<Right>", "<Up>",  "<Down>", "<Home>",      "<End>",    "<C-w>",
	    "<C-u>",   "<C-r>", "<A-CR>", "<Paste:x~y>", "<C-Left>", "<C-Right>"};
	int bad = 0;
	for (int round = 0; round < 300 && !bad; round++) {
		edit_reset(&ed);
		for (int step = 0; step < 120; step++) {
			char seq[64];
			snprintf(seq, sizeof seq, "%s",
			         pieces[rnd() % (sizeof pieces / sizeof pieces[0])]);
			int last;
			feed(seq, &last);
			if (ed.cur > ed.buf.n || ed.buf.s[ed.buf.n] != '\0' ||
			    (ed.cur < ed.buf.n &&
			     ((unsigned char)ed.buf.s[ed.cur] & 0xC0) == 0x80)) {
				bad = 1;
				printf("# broken after %s in round %d: [%s] cur %zu\n", seq,
				       round, ed.buf.s, ed.cur);
				break;
			}
		}
	}
	CHECK(!bad, "36000 random keys keep the cursor on a character");
}

static int mark_at(const char *s, size_t want_a, size_t want_b) {
	size_t a, b;
	int found = edit_mark(s, strlen(s), &a, &b);
	if (want_a == (size_t)-1)
		return !found;
	return found && a == want_a && b == want_b;
}

static int now(const char *want) {
	if (ed.buf.n == strlen(want) && !memcmp(ed.buf.s, want, ed.buf.n))
		return 1;
	printf("# got \"%.*s\" at %zu, want \"%s\"\n", (int)ed.buf.n, ed.buf.s,
	       ed.cur, want);
	return 0;
}

static void loaded(const char *s) {
	edit_reset(&ed);
	edit_replace(&ed, 0, 0, s, strlen(s));
}

static void t_marks(void) {
	int last;
	CHECK(mark_at("sudo -u root <command>", 13, 22), "a mark");
	CHECK(mark_at("ssh -L <port>:h:1", 7, 13), "a mark glued to text");
	CHECK(mark_at("echo '<x>' \"<y>\" \\<z> <w>", 22, 25),
	      "quoted and escaped marks are text");
	CHECK(mark_at("echo 'it''s <x>' <y>", 17, 20), "two quotes stay inside");
	CHECK(mark_at("a <b c> <> x<y", (size_t)-1, 0), "not marks");
	loaded("sudo -u root <command>");
	CHECK(ed.cur == 13 && ed.mode == EDIT_INSERT,
	      "a loaded command puts the cursor on its first mark");
	feed("id", &last);
	CHECK(now("sudo -u root id") && ed.cur == 15,
	      "typing over a fresh mark replaces it");
	feed("<Esc>u", &last);
	CHECK(now("sudo -u root <command>"), "and one undo brings it back");
	loaded("ssh <destination>");
	feed("<Left>x", &last);
	CHECK(now("sshx <destination>"), "a move leaves the mark as text");
	loaded("ssh <destination>");
	feed("<Paste:web>", &last);
	CHECK(now("ssh web"), "a paste replaces the mark too");
	loaded("ls -l");
	CHECK(ed.cur == 5, "without marks the cursor goes to the end");
	state("x; LANG=C so|rt -k <key> f > out && y", 'n');
	feed("?", &last);
	CHECK(last == EDIT_HELP && ed.help_a == 10 && ed.help_b == 25 &&
	          !strcmp(ed.help, "sort"),
	      "? takes the simple command under the cursor");
	edit_replace(&ed, ed.help_a, ed.help_b, "sort -k 2 f", 11);
	CHECK(now("x; LANG=C sort -k 2 f > out && y") && ed.cur == 21,
	      "and its answer replaces just that part");
	state("echo 'a; b' && gr|ep x", 'n');
	feed("?", &last);
	CHECK(last == EDIT_HELP && ed.help_a == 15 && ed.help_b == 21,
	      "the command after another");
}

int main(void) {
	edit_init(&ed);
	t_torture();
	t_insert();
	t_motions();
	t_operators();
	t_visual();
	t_history();
	t_menu();
	t_abbr();
	t_keys();
	t_marks();
	edit_free(&ed);
	return test_summary();
}
