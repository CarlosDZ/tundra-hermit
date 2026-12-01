#include "arena.c"
#include "config.c"
#include "prompt.c"
#include "strops.c"
#include "test.h"
#include "trust.c"
#include "vars.c"

static char dir[200];

static int fake_fn(void *ctx, const char *name, struct obuf *out) {
	(void)ctx;
	if (!strcmp(name, "clock")) {
		ob_adds(out, "12:00  \nsecond line\n");
		return 0;
	}
	if (!strcmp(name, "ctl")) {
		ob_adds(out, "a\x1b[31m\x01"
		             "b");
		return 0;
	}
	return -1;
}

static const char *expand(const char *tmpl, const char *git, int status) {
	static char out[512];
	struct prompt_in in = {"~/src", git,   status,  fake_fn,
	                       NULL,    "ana", "tundra"};
	struct obuf b = {0};
	prompt_expand(tmpl, &in, &b);
	size_t n = b.n;
	if (n >= 8 && !memcmp(b.s, "\x1b[1m", 4) &&
	    !memcmp(b.s + n - 4, "\x1b[0m", 4))
		snprintf(out, sizeof out, "%.*s", (int)(n - 8), b.s + 4);
	else
		snprintf(out, sizeof out, "not bold");
	ob_free(&b);
	return out;
}

static void t_expand(void) {
	CHECK(!strcmp(expand(PROMPT_DEFAULT, "main", 0),
	              "[\x1b[32mana\x1b[39m@\x1b[32mtundra\x1b[39m] "
	              "\x1b[34m~/src\x1b[39m (\x1b[36mmain\x1b[39m) >> "),
	      "the default prompt shows user, system, folder and branch, in bold");
	struct prompt_in root = {"/etc", NULL, 0, NULL, NULL, "root", "tundra", 1};
	struct obuf b = {0};
	prompt_expand(PROMPT_DEFAULT, &root, &b);
	CHECK(b.s && !strcmp(b.s,
	                     "\x1b[1m[\x1b[31mroot\x1b[39m@\x1b[32mtundra\x1b[39m] "
	                     "\x1b[34m/etc\x1b[39m >> \x1b[0m"),
	      "root is red");
	ob_free(&b);
	CHECK(!strcmp(expand("{dir} {mark >>} ", NULL, 1),
	              "\x1b[34m~/src\x1b[39m \x1b[31m>>\x1b[39m "),
	      "after a failure the mark is red");
	CHECK(!strcmp(expand(PROMPT_DEFAULT, NULL, 2),
	              "[\x1b[32mana\x1b[39m@\x1b[32mtundra\x1b[39m] "
	              "\x1b[34m~/src\x1b[39m \x1b[31m>>\x1b[39m "),
	      "outside a repo the branch goes with its brackets and its space");
	CHECK(!strcmp(expand("[{git}] ({git}) ({git}] x", NULL, 0), "(] x"),
	      "only an empty hole between a matching pair takes it");
	CHECK(!strcmp(expand("{dir} {status}> ", NULL, 2),
	              "\x1b[34m~/src\x1b[39m \x1b[31m2\x1b[39m> "),
	      "a failed status shows its number");
	CHECK(!strcmp(expand("[{fn clock}] ", NULL, 0), "[12:00] "),
	      "{fn name} takes the first line of the function, trimmed");
	CHECK(!strcmp(expand("{fn ctl}|{fn nope} x", NULL, 0), "a\x1b[31mb|x"),
	      "a function may color its part, and a failing one is empty");
	CHECK(!strcmp(expand("{nope} {dir", NULL, 0), "{nope} {dir"),
	      "unknown or open holes stay as they are");
	CHECK(!strcmp(expand("$ ", NULL, 0), "$ "), "plain text stays");
}

static void t_dir(void) {
	struct obuf b = {0};
	prompt_dir("/home/ana/src", "/home/ana", &b);
	CHECK(!strcmp(b.s, "~/src"), "the home becomes ~");
	b.n = 0;
	prompt_dir("/home/ana", "/home/ana/", &b);
	CHECK(!strcmp(b.s, "~"), "the home itself is ~");
	b.n = 0;
	prompt_dir("/home/anabel", "/home/ana", &b);
	CHECK(!strcmp(b.s, "/home/anabel"), "a longer name is not the home");
	b.n = 0;
	prompt_dir("/etc", "/", &b);
	CHECK(!strcmp(b.s, "/etc"), "a home of / is left alone");
	ob_free(&b);
}

static void put(const char *rel, const char *text) {
	char path[400];
	snprintf(path, sizeof path, "%s/%s", dir, rel);
	FILE *f = fopen(path, "w");
	if (f) {
		fputs(text, f);
		fclose(f);
	}
}

static void mk(const char *rel) {
	char path[400];
	snprintf(path, sizeof path, "%s/%s", dir, rel);
	mkdir(path, 0755);
}

static const char *branch(const char *rel) {
	static char out[128];
	char path[400];
	snprintf(path, sizeof path, "%s%s%s", dir, *rel ? "/" : "", rel);
	struct obuf b = {0};
	int rc = git_branch(path, &b);
	snprintf(out, sizeof out, "%s", rc == 0 ? b.s : "-");
	ob_free(&b);
	return out;
}

static void t_git(void) {
	mk("repo");
	mk("repo/.git");
	mk("repo/a");
	mk("repo/a/b");
	put("repo/.git/HEAD", "ref: refs/heads/main\n");
	CHECK(!strcmp(branch("repo"), "main"), "the branch of a repo");
	CHECK(!strcmp(branch("repo/a/b"), "main"), "from a folder deep inside");
	put("repo/.git/HEAD", "ref: refs/heads/feature/x\n");
	CHECK(!strcmp(branch("repo/a"), "feature/x"), "a branch with a slash");
	put("repo/.git/HEAD", "0123456789abcdef0123456789abcdef01234567\n");
	CHECK(!strcmp(branch("repo"), "0123456"), "a detached head shows its hash");
	mk("wt");
	mk("store");
	put("store/HEAD", "ref: refs/heads/tmp/m8\n");
	put("wt/.git", "gitdir: ../store\n");
	CHECK(!strcmp(branch("wt"), "tmp/m8"), "a worktree follows its gitdir");
	mk("plain");
	CHECK(!strcmp(branch("plain"), "-"), "a folder outside any repo");
	CHECK(git_branch("relative", NULL) == -1, "a relative path is refused");
}

static const char *conf(const char *text, char *warnbuf, size_t wn) {
	static char out[512];
	static struct tconf g;
	struct conf c = {0};
	struct strlist w = {0};
	if (tconf_parse(text, strlen(text), &g) < 0)
		return "parse error";
	conf_read(&g, &c, &w);
	snprintf(out, sizeof out, "prompt=%s", c.prompt ? c.prompt : "-");
	for (size_t i = 0; i < c.abbr_names.n; i++) {
		strcat(out, " ");
		strcat(out, c.abbr_names.v[i]);
		strcat(out, "=");
		strcat(out, c.abbr_values.v[i]);
	}
	for (size_t i = 0; i < c.env_names.n; i++) {
		strcat(out, " $");
		strcat(out, c.env_names.v[i]);
		strcat(out, "=");
		strcat(out, c.env_values.v[i]);
	}
	warnbuf[0] = '\0';
	for (size_t i = 0; i < w.n; i++) {
		strncat(warnbuf, w.v[i], wn - strlen(warnbuf) - 2);
		strcat(warnbuf, ";");
	}
	sl_free(&w);
	conf_free(&c);
	return out;
}

static void t_conf(void) {
	char w[256];
	const char *got =
	    conf("prompt = \"{dir}> \"\nabbr {\n\tgco = git checkout\n"
	         "\tgst = git status\n}\nenv {\n\tEDITOR = icevim\n}\n",
	         w, sizeof w);
	CHECK(!strcmp(got, "prompt={dir}>  gco=git checkout gst=git status "
	                   "$EDITOR=icevim") &&
	          !w[0],
	      "prompt, abbreviations and environment are read");
	got = conf("abbr {\n\tg = git\n}\nabbr {\n\tg = grep\n}\n", w, sizeof w);
	CHECK(!strcmp(got, "prompt=- g=grep"), "a later abbreviation wins");
	got = conf("colour = red\nkeys {\n\ta = b\n}\nenv {\n\tbad-name = x\n}\n",
	           w, sizeof w);
	CHECK(!strcmp(w, "1: unknown key colour;2: unknown block keys;6: bad "
	                 "variable name bad-name;"),
	      "unknown keys and blocks are reported with their line");
}

int main(void) {
	snprintf(dir, sizeof dir, "%s/hermit-prompt.XXXXXX",
	         getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
	if (!mkdtemp(dir)) {
		perror("mkdtemp error");
		return 1;
	}
	t_expand();
	t_dir();
	t_git();
	t_conf();
	char cmd[300];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
	if (system(cmd) != 0)
		return 1;
	return test_summary();
}
