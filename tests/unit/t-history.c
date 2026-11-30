#include <sys/wait.h>

#include "arena.c"
#include "history.c"
#include "strops.c"
#include "test.h"
#include "vars.c"

static char dir[200];

static void t_escape(void) {
	const char *cases[] = {
	    "plain", "a\nb", "back\\slash", "\\n literal", "end\\", "\n\n", ""};
	int ok = 1;
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		struct obuf e = {0}, u = {0};
		hist_escape(cases[i], strlen(cases[i]), &e);
		if (e.s && memchr(e.s, '\n', e.n))
			ok = 0;
		hist_unescape(e.s ? e.s : "", e.n, &u);
		if (u.n != strlen(cases[i]) || memcmp(u.s ? u.s : "", cases[i], u.n))
			ok = 0;
		ob_free(&e);
		ob_free(&u);
	}
	CHECK(ok, "escaping keeps every entry on one line and comes back");
}

static char *session[] = {"git status", "make check", "echo 'a b' c"};
static char *all[] = {"git commit -m x", "ls -la", "git status", "Make all",
                      "git checkout main"};
static const struct hist_lists lists = {session, 3, all, 5};

static const char *found(const char *query) {
	static char out[512];
	const char *m[10];
	size_t n = hist_search(&lists, query, m, 10);
	out[0] = '\0';
	for (size_t i = 0; i < n; i++) {
		if (i)
			strcat(out, "|");
		strcat(out, m[i]);
	}
	return out;
}

static void t_search(void) {
	CHECK(strcmp(found("git"),
	             "git status|git checkout main|git commit -m x") == 0,
	      "search lists the session first, newest first, without repeats");
	CHECK(strcmp(found("MAKE"), "make check|Make all") == 0,
	      "search ignores case");
	CHECK(strcmp(found("git ma"), "git checkout main") == 0,
	      "every word of the query must appear");
	CHECK(strcmp(found("zzz"), "") == 0, "no match, empty list");
	CHECK(strcmp(found(""), "echo 'a b' c|make check|git status|git checkout "
	                        "main|Make all|ls -la|git commit -m x") == 0,
	      "an empty query lists everything");
}

static void t_hint(void) {
	const char *h = hist_hint(&lists, "git ", 4);
	CHECK(h && strcmp(h, "status") == 0,
	      "the hint comes from the newest match");
	h = hist_hint(&lists, "git c", 5);
	CHECK(h && strcmp(h, "heckout main") == 0,
	      "the hint falls back to the shared history, newest first");
	CHECK(!hist_hint(&lists, "git status", 10), "a full match gives no hint");
	CHECK(!hist_hint(&lists, "", 0), "an empty line gives no hint");
}

static const char *bang(const char *w) {
	static char out[256];
	struct obuf b = {0};
	int ok = hist_bang(&lists, w, strlen(w), &b);
	snprintf(out, sizeof out, "%s", ok ? (b.s ? b.s : "") : "-");
	ob_free(&b);
	return out;
}

static void t_bang(void) {
	CHECK(strcmp(bang("!!"), "echo 'a b' c") == 0, "!! is the last command");
	CHECK(strcmp(bang("!$"), "c") == 0, "!$ is its last word");
	CHECK(strcmp(bang("!ma"), "make check") == 0, "!text searches the session");
	CHECK(strcmp(bang("!ls"), "ls -la") == 0, "then the shared history");
	CHECK(strcmp(bang("!="), "-") == 0, "!= is left alone");
	CHECK(strcmp(bang("!nothing"), "-") == 0, "no match is left alone");
	char *one[] = {"cp a 'b c'"};
	struct hist_lists l = {one, 1, NULL, 0};
	struct obuf b = {0};
	hist_bang(&l, "!$", 2, &b);
	CHECK(b.s && strcmp(b.s, "'b c'") == 0, "!$ keeps a quoted word whole");
	ob_free(&b);
	struct hist_lists none = {NULL, 0, NULL, 0};
	CHECK(!hist_bang(&none, "!!", 2, &b), "!! without a session is left alone");
}

static size_t count_lines(const char *path) {
	FILE *f = fopen(path, "r");
	if (!f)
		return 0;
	size_t n = 0;
	int c;
	while ((c = fgetc(f)) != EOF)
		n += c == '\n';
	fclose(f);
	return n;
}

static void t_file(void) {
	struct history a, b;
	history_init(&a, dir);
	history_init(&b, dir);
	CHECK(history_load(&a) == 0 && a.all.n == 0, "a missing file is empty");
	history_add(&a, "first", 5);
	history_add(&a, "two\nlines", 9);
	history_load(&b);
	CHECK(b.all.n == 2 && strcmp(b.all.v[1], "two\nlines") == 0,
	      "another session reads the entries, newlines included");
	history_add(&a, "third", 5);
	history_load(&b);
	CHECK(b.all.n == 3 && strcmp(b.all.v[2], "third") == 0,
	      "and later only the new ones");
	struct stat st;
	char sub[300];
	snprintf(sub, sizeof sub, "%s/.local/state/tundra/hermit", dir);
	CHECK(stat(a.path, &st) == 0 && (st.st_mode & 0777) == 0600 &&
	          stat(sub, &st) == 0 && (st.st_mode & 0777) == 0700,
	      "the file is 0600 in a 0700 folder");
	int fd = open(a.path, O_WRONLY | O_APPEND);
	ssize_t w = write(fd, "half", 4);
	close(fd);
	history_load(&b);
	CHECK(w == 4 && b.all.n == 3, "a line still being written is not read");
	fd = open(a.path, O_WRONLY | O_APPEND);
	w = write(fd, "done\n", 5);
	close(fd);
	history_load(&b);
	CHECK(w == 5 && b.all.n == 4 && strcmp(b.all.v[3], "halfdone") == 0,
	      "it is read once complete");
	history_free(&a);
	history_free(&b);
}

static void t_trim(void) {
	struct history h;
	history_init(&h, dir);
	unlink(h.path);
	h.trim_bytes = 2000;
	h.keep = 20;
	char buf[64];
	for (int i = 0; i < 300; i++) {
		snprintf(buf, sizeof buf, "command number %d", i % 50);
		history_add(&h, buf, strlen(buf));
	}
	history_load(&h);
	int ok = h.all.n <= 2000 / 10 && h.all.n >= 20;
	for (size_t i = 0; i < h.all.n && ok; i++)
		for (size_t j = i + 1; j < h.all.n && j < 20; j++)
			if (i < 20 && strcmp(h.all.v[i], h.all.v[j]) == 0)
				ok = 0;
	CHECK(ok, "a large file is cut down to the newest unique entries");
	CHECK(strcmp(h.all.v[h.all.n - 1], "command number 49") == 0,
	      "the newest entry survives the cut");
	history_free(&h);
}

static void writer(int id, int n, size_t trim) {
	struct history h;
	history_init(&h, dir);
	h.trim_bytes = trim;
	char buf[512];
	for (int i = 0; i < n; i++) {
		int len =
		    snprintf(buf, sizeof buf, "writer %d entry %d\nsecond line %s", id,
		             i, "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx");
		history_add(&h, buf, (size_t)len);
	}
	history_free(&h);
}

static void t_concurrent(size_t trim, const char *what) {
	struct history h;
	history_init(&h, dir);
	unlink(h.path);
	enum { PER = 2000 };
	pid_t p[2];
	for (int k = 0; k < 2; k++) {
		fflush(NULL);
		p[k] = fork();
		if (p[k] == 0) {
			writer(k, PER, trim);
			_exit(0);
		}
	}
	for (int k = 0; k < 2; k++)
		waitpid(p[k], NULL, 0);
	history_load(&h);
	int seen[2][PER];
	memset(seen, 0, sizeof seen);
	int bad = 0;
	for (size_t i = 0; i < h.all.n; i++) {
		int id, n;
		char tail[256];
		if (sscanf(h.all.v[i], "writer %d entry %d\nsecond line %255s", &id, &n,
		           tail) != 3 ||
		    id < 0 || id > 1 || n < 0 || n >= PER || strlen(tail) != 42) {
			bad = 1;
			continue;
		}
		seen[id][n]++;
	}
	for (int k = 0; k < 2; k++)
		for (int i = 0; i < PER; i++)
			if (seen[k][i] != 1)
				bad = 1;
	if (trim < HIST_TRIM_BYTES) {
		int last[2] = {-1, -1};
		for (size_t i = 0; i < h.all.n; i++) {
			int id, n;
			if (sscanf(h.all.v[i], "writer %d entry %d", &id, &n) == 2 &&
			    id >= 0 && id < 2) {
				if (n <= last[id])
					bad = 2;
				last[id] = n;
			}
		}
		if (bad == 1)
			bad = 0;
		for (size_t i = 0; i < h.all.n && !bad; i++) {
			int id, n;
			char tail[256];
			if (sscanf(h.all.v[i], "writer %d entry %d\nsecond line %255s", &id,
			           &n, tail) != 3 ||
			    strlen(tail) != 42)
				bad = 3;
		}
		CHECK(!bad && last[0] == PER - 1 && last[1] == PER - 1 &&
		          h.all.n == count_lines(h.path),
		      what);
	} else {
		CHECK(!bad && h.all.n == 2 * PER && count_lines(h.path) == 2 * PER,
		      what);
	}
	history_free(&h);
}

int main(void) {
	snprintf(dir, sizeof dir, "%s/hermit-hist.XXXXXX",
	         getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
	if (!mkdtemp(dir)) {
		perror("mkdtemp error");
		return 1;
	}
	t_escape();
	t_search();
	t_hint();
	t_bang();
	t_file();
	t_trim();
	t_concurrent(HIST_TRIM_BYTES,
	             "two sessions writing at once lose and mix nothing");
	t_concurrent(64 * 1024, "nor while the file is being cut down");
	char cmd[300];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
	if (system(cmd) != 0)
		return 1;
	return test_summary();
}
