#include "test.h"

#include "pty.h"

#define ESC_KITTY "\x1b[27u"

static int seen(struct term *t, const char *want, int ms) {
	return expect(t, want, ms) != NULL;
}

static void editing(void) {
	struct term t;
	CHECK(term_open(&t) == 0, "hermit starts on a terminal");
	CHECK(seen(&t, "> ", 5000), "it shows a prompt");
	send(&t, "echo abc");
	pause_ms(100);
	send(&t, ESC_KITTY);
	send(&t, "0wcwXYZ");
	send(&t, ESC_KITTY);
	send(&t, "\r");
	CHECK(seen(&t, "\nXYZ\n", 5000), "Esc from kitty and cw edit the line");
	ready(&t);
	send(&t, "echo def");
	pause_ms(100);
	send(&t, "\x1b");
	pause_ms(150);
	send(&t, "bDAghi\r");
	CHECK(seen(&t, "\nghi\n", 5000), "a classic Esc alone goes to normal mode");
	ready(&t);
	send(&t, "for i in 1 2 {\r");
	send(&t, "echo n$i\r");
	send(&t, "}\r");
	CHECK(seen(&t, "\nn1\nn2\n", 5000),
	      "a command over several lines runs whole");
	ready(&t);
	send(&t, "\x1b[A");
	pause_ms(100);
	send(&t, ESC_KITTY);
	send(&t, "kwix\r");
	CHECK(seen(&t, "\nxn1\nxn2\n", 5000),
	      "a command over several lines is edited and runs whole");
	ready(&t);
	send(&t, "\x1b[200~echo p1\recho p2\x1b[201~");
	pause_ms(300);
	term_read(&t, 200);
	CHECK(!strstr(t.buf + t.pos, "\np1\n"), "a paste does not run by itself");
	send(&t, "\r");
	CHECK(seen(&t, "\np1\np2\n", 5000), "Enter runs the whole paste");
	ready(&t);
	send(&t, "echo gone\x03");
	CHECK(seen(&t, "^C\n", 5000), "Ctrl+C cancels the line");
	ready(&t);
	send(&t, "\x1b[A\r");
	CHECK(seen(&t, "\ngone\n", 5000), "the cancelled line comes back with Up");
	ready(&t);
	send(&t, "ls");
	pause_ms(100);
	send(&t, ESC_KITTY);
	send(&t, "?");
	CHECK(seen(&t, "Usage: ls", 5000), "? shows the --help of the command");
	send(&t, "q");
	ready(&t);
	send(&t, "A x\r");
	CHECK(seen(&t, "ls: cannot access 'x'", 5000),
	      "after the help the line is still there");
	ready(&t);
	send(&t, "\x04");
	int ws = term_wait(&t);
	CHECK(ws != -1 && WIFEXITED(ws), "Ctrl+D on an empty line leaves");
	if (ws == -1 || !WIFEXITED(ws))
		dump_tail(&t, ws);
	term_close(&t);
}

int main(void) {
	editing();
	return test_summary();
}
