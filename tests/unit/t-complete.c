#include "arena.c"
#include "complete.c"
#include "strops.c"
#include "test.h"
#include "vars.c"

static const char *const cmds[] = {"git", "grep", "gzip", "ls", "cat"};
static const char *const varnames[] = {"HOME", "HOSTNAME", "PATH"};

static const struct {
	const char *dir, *name;
	int is_dir, exec;
} fs[] = {
    {"", "src", 1, 0},        {"", "README.md", 0, 0}, {"", "run.sh", 0, 1},
    {"", "My Docs", 1, 0},    {"", ".hidden", 0, 0},   {"src/", "main.c", 0, 0},
    {"src/", "util.c", 0, 0}, {"src/", "sub", 1, 0},
};

static const char spec_git[] = "option = --version Print the version\n"
                               "sub = checkout Switch branches\n"
                               "sub = cherry-pick Apply commits\n"
                               "sub = commit Record changes\n"
                               "sub = log Show logs\n"
                               "sub = stash Stash away changes\n"
                               "checkout {\n"
                               "\trun = \"git branches\"\n"
                               "}\n"
                               "stash {\n"
                               "\tsub = push Save changes\n"
                               "\tsub = pop Apply and drop\n"
                               "}\n"
                               "log {\n"
                               "\trun = \"git branches\"\n"
                               "\tfiles = yes\n"
                               "}\n";

static const char man_ls[] =
    ".TH LS 1\n.SH OPTIONS\n.TP\n\\fB\\-a\\fR, \\fB\\-\\-all\\fR\n"
    "do not ignore entries starting with .\n.TP\n\\fB\\-A\\fR, "
    "\\fB\\-\\-almost\\-all\\fR\ndo not list implied . and ..\n"
    ".TP\n\\fB\\-\\-color\\fR[=\\fI\\,WHEN\\/\\fR]\ncolorize the output.\n";

static const char man_checkout[] =
    ".TH GIT-CHECKOUT 1\n.PP\n\\fB\\-q\\fR, \\fB\\-\\-quiet\\fR\n.RS 4\n"
    "Quiet.\n.RE\n.TP\n\\fB\\-q\\fR, \\fB\\-\\-quiet\\fR\nQuiet, "
    "suppress feedback messages.\n";

static void f_commands(void *ctx, const char *prefix, struct cands *out) {
	(void)ctx;
	for (size_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++)
		if (!strncmp(cmds[i], prefix, strlen(prefix)))
			cands_add(out, cmds[i], strlen(cmds[i]), NULL, 0);
}

static void f_variables(void *ctx, const char *prefix, struct cands *out) {
	(void)ctx;
	for (size_t i = 0; i < 3; i++)
		if (!strncmp(varnames[i], prefix, strlen(prefix)))
			cands_add(out, varnames[i], strlen(varnames[i]), NULL, 0);
}

static void f_files(void *ctx, const char *dir, const char *prefix, int which,
                    struct cands *out) {
	(void)ctx;
	if (!strcmp(dir, "./"))
		dir = "";
	for (size_t i = 0; i < sizeof fs / sizeof fs[0]; i++) {
		if (strcmp(fs[i].dir, dir) ||
		    strncmp(fs[i].name, prefix, strlen(prefix)))
			continue;
		if (fs[i].name[0] == '.' && prefix[0] != '.')
			continue;
		if (which == FILES_DIRS && !fs[i].is_dir)
			continue;
		if (which == FILES_EXEC && !fs[i].is_dir && !fs[i].exec)
			continue;
		cands_add(out, fs[i].name, strlen(fs[i].name), NULL, fs[i].is_dir);
	}
}

static int f_spec(void *ctx, const char *cmd, struct tconf *g) {
	(void)ctx;
	if (strcmp(cmd, "git"))
		return -1;
	return tconf_parse(spec_git, sizeof spec_git - 1, g);
}

static int f_run(void *ctx, const char *cmd, struct obuf *out) {
	(void)ctx;
	if (strcmp(cmd, "git branches"))
		return -1;
	ob_adds(out, "main\nfeature-one\nfeature-two\n\n");
	return 0;
}

static int f_man(void *ctx, const char *name, struct obuf *out) {
	(void)ctx;
	if (!strcmp(name, "ls"))
		ob_adds(out, man_ls);
	else if (!strcmp(name, "git-checkout"))
		ob_adds(out, man_checkout);
	else
		return -1;
	return 0;
}

static const struct comp_env env = {NULL,   f_commands, f_variables, f_files,
                                    f_spec, f_run,      f_man};

static void c(const char *line, const char *want, size_t want_start) {
	struct cands out = {0};
	size_t start = 99;
	complete(line, strlen(line), &env, &out, &start);
	const char *orig = line;
	(void)orig;
	char got[512] = "";
	for (size_t i = 0; i < out.n; i++) {
		if (i)
			strcat(got, "|");
		strcat(got, out.v[i].text);
	}
	cands_free(&out);
	char shown[128];
	snprintf(shown, sizeof shown, "%s", line);
	for (char *q = shown; *q; q++)
		if (*q == '\n')
			*q = '/';
	line = shown;
	if (!strcmp(got, want) && start == want_start) {
		test_pass++;
		printf("ok - complete [%s]\n", line);
	} else {
		test_fail++;
		printf("not ok - complete [%s]\n#   got:  %s at %zu\n#   want: %s at "
		       "%zu\n",
		       line, got, start, want, want_start);
	}
}

static void t_complete(void) {
	c("gi", "git", 0);
	c("g", "git|grep|gzip", 0);
	c("", "cat|git|grep|gzip|ls", 0);
	c("ls s", "src/", 3);
	c("ls src/m", "src/main.c", 3);
	c("ls src/", "src/main.c|src/sub/|src/util.c", 3);
	c("ls ", "My Docs/|README.md|run.sh|src/", 3);
	c("ls .h", ".hidden", 3);
	c("cat < R", "README.md", 6);
	c("cat <R", "README.md", 5);
	c("./r", "./run.sh", 0);
	c("echo $HO", "$HOME|$HOSTNAME", 5);
	c("echo ${PA", "${PATH}", 5);
	c("git ch", "checkout|cherry-pick", 4);
	c("git checkout fe", "feature-one|feature-two", 13);
	c("git checkout ", "feature-one|feature-two|main", 13);
	c("git checkout --q", "--quiet", 13);
	c("git --ver", "--version", 4);
	c("git -C x ch", "checkout|cherry-pick", 9);
	c("git stash p", "pop|push", 10);
	c("git stash push x", "", 15);
	c("git log R", "README.md", 8);
	c("sudo git ch", "checkout|cherry-pick", 9);
	c("sudo -E env A=1 git ch", "checkout|cherry-pick", 20);
	c("ls --a", "--all|--almost-all", 3);
	c("ls --c", "--color", 3);
	c("cat --x", "", 4);
	c("cd s", "src/", 3);
	c("cd ", "My Docs/|src/", 3);
	c("a | gi", "git", 4);
	c("a && gi", "git", 5);
	c("if gi", "git", 3);
	c("{ gi", "git", 2);
	c("X=1 gi", "git", 4);
	c("ls 'R", "README.md", 3);
	c("ls \"My D", "My Docs/", 3);
	c("ls My\\ D", "My Docs/", 3);
	c("echo a; ls s", "src/", 11);
	c("ls x\\\n  s", "src/", 8);
}

static void t_parts(void) {
	struct obuf b = {0};
	comp_escape("My Docs", &b);
	comp_escape(" a$b(c)*", &b);
	comp_escape("#x~/y#", &b);
	CHECK(b.s && !strcmp(b.s, "My\\ Docs\\ a\\$b\\(c\\)\\*\\#x~/y#"),
	      "escaping keeps names one word and literal");
	ob_free(&b);
	struct cands x = {0};
	cands_add(&x, "feature-one", 11, NULL, 0);
	cands_add(&x, "feature-two", 11, NULL, 0);
	CHECK(comp_common(&x) == 8, "the common prefix");
	cands_add(&x, "fé", 3, NULL, 0);
	cands_add(&x, "fè", 3, NULL, 0);
	CHECK(comp_common(&x) == 1, "the common prefix does not split a character");
	cands_free(&x);
}

static const char *opts(const char *troff) {
	static char out[512];
	struct cands c = {0};
	man_options(troff, strlen(troff), &c);
	out[0] = '\0';
	for (size_t i = 0; i < c.n; i++) {
		if (i)
			strcat(out, "|");
		strcat(out, c.v[i].text);
		if (c.v[i].desc) {
			strcat(out, "=");
			strcat(out, c.v[i].desc);
		}
	}
	cands_free(&c);
	return out;
}

static void t_man(void) {
	CHECK(!strcmp(opts(man_ls), "-a=do not ignore entries starting with "
	                            ".|--all=do not ignore entries starting with "
	                            ".|-A=do not list implied . and ..|--almost-"
	                            "all=do not list implied . and ..|--color="
	                            "colorize the output"),
	      "man pages made by help2man");
	CHECK(!strcmp(opts(".Sh OPTIONS\n.Bl -tag\n.It Fl a\nShow all.\n.It "
	                   "Fl \\-long Ar n\nLong one.\n"),
	              "-a=Show all|--long=Long one"),
	      "mdoc man pages");
	CHECK(!strcmp(opts(".IP \"\\-x, \\-\\-extra\" 4\nAn extra flag.\n"),
	              "-x=An extra flag|--extra=An extra flag"),
	      ".IP tags");
	CHECK(!strcmp(opts(".TP\n.B \\-\\-verbose\nTalk.\n.TP\n.BI \\-o \" file\"\n"
	                   "Out.\n"),
	              "--verbose=Talk|-o=Out"),
	      ".B and .BI tags");
	CHECK(!strcmp(opts(".TP\nplain words\nnothing.\n"), ""),
	      "a tag without options adds nothing");
	CHECK(!strcmp(opts(""), ""), "an empty page");
}

static unsigned long rnd_state = 88172645463325252UL;

static unsigned long rnd(void) {
	rnd_state ^= rnd_state << 13;
	rnd_state ^= rnd_state >> 7;
	rnd_state ^= rnd_state << 17;
	return rnd_state;
}

static void t_torture(void) {
	static const char *const pieces[] = {"git",   " ",     "ch",
	                                     "'",     "\"",    "\\",
	                                     "\n",    "|",     ";",
	                                     "<",     ">",     "$",
	                                     "${",    "s",     "src/",
	                                     "-",     "--",    "&&",
	                                     "(",     ")",     "{",
	                                     "}",     "sudo",  "X=1",
	                                     "é",     ".TP\n", "\\fB\\-x\\fR",
	                                     "\\f(",  "\\*(",  ".It Fl ",
	                                     ".IP \""};
	int bad = 0;
	for (int round = 0; round < 3000; round++) {
		char text[256];
		size_t n = 0;
		int parts = (int)(rnd() % 12);
		for (int k = 0; k < parts; k++) {
			const char *p = pieces[rnd() % (sizeof pieces / sizeof pieces[0])];
			size_t len = strlen(p);
			if (n + len >= sizeof text)
				break;
			memcpy(text + n, p, len);
			n += len;
		}
		text[n] = '\0';
		struct cands out = {0};
		size_t start = 0;
		complete(text, rnd() % (n + 1), &env, &out, &start);
		if (start > n)
			bad = 1;
		cands_free(&out);
		man_options(text, n, &out);
		cands_free(&out);
	}
	CHECK(!bad, "3000 random lines complete and parse as man pages");
}

int main(void) {
	t_complete();
	t_parts();
	t_man();
	t_torture();
	return test_summary();
}
