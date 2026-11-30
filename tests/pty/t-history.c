#include "test.h"

#include "pty.h"

static int seen(struct term *t, const char *want, int ms) {
	return expect(t, want, ms) != NULL;
}

static int file_has(const char *what) {
	char path[400];
	snprintf(path, sizeof path, "%s/.local/state/tundra/hermit/history",
	         pty_home());
	FILE *f = fopen(path, "r");
	if (!f)
		return 0;
	char buf[8192];
	size_t n = fread(buf, 1, sizeof buf - 1, f);
	fclose(f);
	buf[n] = '\0';
	return strstr(buf, what) != NULL;
}

static void shared(void) {
	struct term a, b;
	CHECK(term_open(&a) == 0 && term_open(&b) == 0, "two hermit start");
	seen(&a, "> ", 5000);
	seen(&b, "> ", 5000);
	send(&a, "echo from-a\r");
	CHECK(seen(&a, "\nfrom-a\n", 5000), "the first one runs a command");
	ready(&a);
	send(&b, "\x12");
	pause_ms(200);
	send(&b, "from-a");
	CHECK(seen(&b, "echo from-a", 5000),
	      "Ctrl+R in the other one lists it at once");
	send(&b, "\r");
	pause_ms(200);
	send(&b, "\r");
	CHECK(seen(&b, "\nfrom-a\n", 5000), "Enter puts it on the line to run");
	ready(&b);
	send(&b, "echo fr");
	pause_ms(200);
	send(&b, "\x0c\r");
	CHECK(seen(&b, "\nfrom-a\n", 5000), "Ctrl+L takes the suggestion");
	send(&a, " echo secret\r");
	CHECK(seen(&a, "\nsecret\n", 5000), "a command with a leading space runs");
	ready(&a);
	send(&a, "echo cancelled\x03");
	CHECK(seen(&a, "^C", 5000), "a cancelled line");
	ready(&a);
	CHECK(file_has("echo from-a") && !file_has("secret") &&
	          !file_has("cancelled"),
	      "neither goes to the file");
	send(&a, "echo bang\r");
	seen(&a, "\nbang\n", 5000);
	ready(&a);
	send(&a, "!!");
	pause_ms(100);
	send(&a, " \r");
	CHECK(seen(&a, "\nbang\n", 5000),
	      "!! and Space show the command, Enter runs it");
	ready(&a);
	send(&a, "echo x y\r");
	seen(&a, "\nx y\n", 5000);
	ready(&a);
	send(&a, "echo !$\r");
	pause_ms(300);
	term_read(&a, 200);
	CHECK(!strstr(a.buf + a.pos, "\ny\n"), "Enter on !$ only expands it");
	send(&a, "\r");
	CHECK(seen(&a, "\ny\n", 5000), "a second Enter runs it");
	send(&a, "exit\r");
	send(&b, "exit\r");
	term_wait(&a);
	term_wait(&b);
	term_close(&a);
	term_close(&b);
}

int main(void) {
	shared();
	return test_summary();
}
