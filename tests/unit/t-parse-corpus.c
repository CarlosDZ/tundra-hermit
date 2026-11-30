#include <dirent.h>

#include "arena.c"
#include "parse.c"
#include "test.h"

static const char *const syntax_errors[] = {
    "same/unterminated-quote.dash",
    "same/placeholder-redirections.dash",
};

static char *slurp(const char *path, size_t *len) {
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	char *buf = NULL;
	size_t cap = 0, n = 0;
	for (;;) {
		if (n + 4096 > cap) {
			cap = cap ? cap * 2 : 8192;
			buf = realloc(buf, cap);
			if (!buf)
				arena_oom();
		}
		size_t r = fread(buf + n, 1, cap - n, f);
		n += r;
		if (r == 0)
			break;
	}
	fclose(f);
	*len = n;
	return buf;
}

static int expected_error(const char *name) {
	if (strncmp(name, "reject/", 7) == 0)
		return 1;
	for (size_t i = 0; i < sizeof syntax_errors / sizeof syntax_errors[0]; i++)
		if (strcmp(name, syntax_errors[i]) == 0)
			return 1;
	return 0;
}

static unsigned long seed = 12345;

static unsigned rnd(void) {
	seed = seed * 6364136223846793005UL + 1442695040888963407UL;
	return (unsigned)(seed >> 33);
}

static void torture(const char *src, size_t len) {
	static const char special[] = "{}()$`'\"\\|&;<>\n#~*[] =\t!0";
	struct arena a;
	struct parse_error e;
	char *buf = malloc(len + 1);
	if (!buf)
		arena_oom();
	for (size_t k = 0; k <= len; k++) {
		arena_init(&a);
		parse_program(&a, src, k, &e);
		arena_free(&a);
	}
	for (int m = 0; m < 500; m++) {
		memcpy(buf, src, len);
		int edits = 1 + (int)(rnd() % 4);
		for (int i = 0; i < edits && len > 0; i++)
			buf[rnd() % len] = special[rnd() % (sizeof special - 1)];
		arena_init(&a);
		parse_program(&a, buf, len, &e);
		arena_free(&a);
	}
	free(buf);
}

static int run_dir(const char *dir) {
	char path[512];
	snprintf(path, sizeof path, "tests/corpus/%s", dir);
	DIR *d = opendir(path);
	if (!d) {
		printf("not ok - cannot open %s\n", path);
		test_fail++;
		return 0;
	}
	int count = 0;
	struct dirent *de;
	while ((de = readdir(d))) {
		if (de->d_name[0] == '.')
			continue;
		char name[512], file[1024];
		snprintf(name, sizeof name, "%s/%s", dir, de->d_name);
		snprintf(file, sizeof file, "tests/corpus/%s", name);
		size_t len;
		char *src = slurp(file, &len);
		if (!src) {
			printf("not ok - cannot read %s\n", file);
			test_fail++;
			continue;
		}
		struct arena a;
		struct parse_error e;
		arena_init(&a);
		struct node *n = parse_program(&a, src, len, &e);
		int want_error = expected_error(name);
		if ((n == NULL) == want_error) {
			test_pass++;
		} else {
			test_fail++;
			if (n)
				printf("not ok - %s parsed but hermit must reject it\n", name);
			else
				printf("not ok - %s: %d:%d %s\n", name, e.line, e.col, e.msg);
		}
		if (!n && want_error && e.incomplete &&
		    strncmp(name, "reject/", 7) == 0) {
			test_fail++;
			printf("not ok - %s is rejected as incomplete: %s\n", name, e.msg);
		}
		arena_free(&a);
		torture(src, len);
		free(src);
		count++;
	}
	closedir(d);
	return count;
}

int main(void) {
	int total = run_dir("same") + run_dir("differs") + run_dir("reject");
	CHECK(total >= 100, "the corpus has its cases");
	printf("# %d corpus cases parsed, each cut at every byte and broken 500 "
	       "times\n",
	       total);
	return test_summary();
}
