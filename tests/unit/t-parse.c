#include "arena.c"
#include "parse.c"
#include "test.h"

#include "dump.h"

static struct arena ar;
static struct parse_error perr;

static const char *ast_n(const char *src, size_t len) {
	static struct dbuf b;
	b.n = 0;
	b.s[0] = '\0';
	struct node *n = parse_program(&ar, src, len, &perr);
	if (!n) {
		snprintf(b.s, sizeof b.s, "error %d:%d%s %s", perr.line, perr.col,
		         perr.incomplete ? " incomplete" : "", perr.msg);
		return b.s;
	}
	dump_node(&b, n);
	return b.s;
}

static const char *ast(const char *src) { return ast_n(src, strlen(src)); }

static void same(const char *src, const char *want) {
	const char *got = ast(src);
	if (strcmp(got, want) == 0) {
		test_pass++;
		printf("ok - %s\n", want);
	} else {
		test_fail++;
		printf("not ok - parse\n#   src:  %s\n#   got:  %s\n#   want: %s\n",
		       src, got, want);
	}
}

static void error_n(const char *src, size_t len, int line, int col,
                    int incomplete, const char *msg) {
	const char *got = ast_n(src, len);
	int ok = strncmp(got, "error", 5) == 0 && perr.line == line &&
	         perr.col == col && perr.incomplete == incomplete &&
	         strstr(perr.msg, msg);
	if (ok) {
		test_pass++;
		printf("ok - error %d:%d %s\n", line, col, msg);
	} else {
		test_fail++;
		printf("not ok - error\n#   src:  %s\n#   got:  %s\n#   want: %d:%d%s "
		       "...%s...\n",
		       src, got, line, col, incomplete ? " incomplete" : "", msg);
	}
}

static void error(const char *src, int line, int col, int incomplete,
                  const char *msg) {
	error_n(src, strlen(src), line, col, incomplete, msg);
}

static void text_of(const char *src, const char *want) {
	struct node *n = parse_program(&ar, src, strlen(src), &perr);
	char got[512] = "";
	struct node *c = n && n->kind == NODE_SEQ ? n->a : n;
	for (; c; c = n->kind == NODE_SEQ ? c->next : NULL) {
		struct node *t = c->kind == NODE_BG ? c->a : c;
		strcat(got, "[");
		strcat(got, t->text ? t->text : "-");
		strcat(got, "]");
	}
	if (strcmp(got, want) == 0) {
		test_pass++;
		printf("ok - text %s\n", want);
	} else {
		test_fail++;
		printf("not ok - text\n#   got:  %s\n#   want: %s\n", got, want);
	}
}

static void texts(void) {
	text_of("sleep 3; echo after", "[sleep 3][echo after]");
	text_of("a | b  |c &", "[a | b  |c]");
	text_of("if a { b }\n\nc", "[if a { b }][c]");
	text_of("cat <<EOF\nx\nEOF\necho y", "[cat <<EOF][echo y]");
	text_of("! grep -q x f", "[! grep -q x f]");
	text_of("x = 1 # note", "[x = 1]");
	text_of("a &&\n b", "[-]");
}

static void lists(void) {
	same("ls -l", "(cmd ls -l)");
	same("a | b | c", "(pipe (cmd a) (cmd b) (cmd c))");
	same("a && b || c", "(or (and (cmd a) (cmd b)) (cmd c))");
	same("a; b & c &detach", "(seq (cmd a) (bg (cmd b)) (detach (cmd c)))");
	same("a & b", "(seq (bg (cmd a)) (cmd b))");
	same("echo &detachx", "(seq (bg (cmd echo)) (cmd detachx))");
	same("! grep -q x f && echo y",
	     "(and (not (cmd grep -q x f)) (cmd echo y))");
	same("", "(seq)");
	same("  # only a comment\n\n", "(seq)");
	same("echo a # comment\necho b", "(seq (cmd echo a) (cmd echo b))");
	same("echo a#b", "(cmd echo a#b)");
	same("echo a \\\n  b", "(cmd echo a b)");
	same("a |\nb", "(pipe (cmd a) (cmd b))");
	same("a \\\n| b", "(pipe (cmd a) (cmd b))");
	same("a &&\n\nb", "(and (cmd a) (cmd b))");
}

static void words(void) {
	same("echo 'a b' \"c $x d\" e\\ f",
	     "(cmd echo 'a b' \"'c '$x' d'\" e' 'f)");
	same("echo '' \"\" 'it''s'", "(cmd echo '' \"''\" 'it's')");
	same("echo a'' ''b", "(cmd echo a'' b)");
	same("echo \"a\\nb\\t\\$c \\\"q\\\" \\d\"",
	     "(cmd echo \"'a\\nb\\t$c \"q\" \\\\d'\")");
	same("echo $x $1 $@ $# $? $$ $x[1] $x[2..3] $x[-1] $ x$",
	     "(cmd echo $x $1 $@ $# $? $$ $x[1] $x[2..3] $x[-1] $ x$)");
	same("echo $PWD[a b]", "(cmd echo $PWD[a b])");
	same("echo ${x} ${#x} ${x:-a b} ${x%%.*} ${x#*.} ${PWD##*/} ${1:-d} ${#}",
	     "(cmd echo ${x} ${#x} ${x:-a b} ${x%%.*} ${x#*.} ${PWD##*/} ${1:-d} "
	     "${#})");
	same("echo \"${x:+set}\" ${y=v} ${z?no}",
	     "(cmd echo \"${x:+'set'}\" ${y=v} ${z?no})");
	same("echo \"${f%%.*}\" \"${f#'*'}\"",
	     "(cmd echo \"${f%%.*}\" \"${f#'*'}\")");
	same("echo $(ls | wc -l) `uname -s`",
	     "(cmd echo $((pipe (cmd ls) (cmd wc -l))) $((cmd uname -s)))");
	same("echo \"Kernel: `uname -s`\"",
	     "(cmd echo \"'Kernel: '$((cmd uname -s))\")");
	same("echo $((i + 1)) $(( (2+3)*4 ))",
	     "(cmd echo $((i + 1)) $(( (2+3)*4 )))");
	same("echo $( (cd x) )", "(cmd echo $((sub (cmd cd x))))");
	same("echo $((cd x) && y)", "(cmd echo $((and (sub (cmd cd x)) (cmd y))))");
	same("cd ~/x ~bob/y a~b ~", "(cmd cd ~/x ~bob/y a~b ~)");
	same("PATH=~/bin:~/x", "(assign PATH=~/bin:~/x)");
	same("find . -exec file {} \\;", "(cmd find . -exec file {} ';')");
	same("echo {1..5} a{b,c} {}", "(cmd echo {1..5} a{b,c} {})");
	same("ls **(h) *(fd) x* *.c(h)", "(cmd ls **(h) *(fd) x* *.c(h))");
	same("[xchroot /mnt] # passwd", "(cmd [xchroot /mnt])");
	same("JQ_COLORS=\"0;90\" ./jq -n '{f: 1}'",
	     "(cmd JQ_COLORS=\"'0;90'\" ./jq -n '{f: 1}')");
}

static void redirs(void) {
	same("c >out 2>&1 <in >>log 2>/dev/null >&2 &>all &>>all2",
	     "(cmd c 1>out 2>&1 0<in 1>>log 2>/dev/null 1>&2 &>all &>>all2)");
	same("c err>e err>>e2 err>out out>err out>o 3<&0 4>&- >| f",
	     "(cmd c 2>e 2>>e2 2>&1 1>&2 1>o 3>&0 4>&- 1>f)");
	same("echo err>output", "(cmd echo 2>output)");
	same("cat <<< \"x y\"", "(cmd cat 0<<<\"'x y'\")");
	same("cat <<EOF\na\\nb $x \\$y\nEOF\n",
	     "(cmd cat 0<<EOF['a\\\\nb '$x' $y\\n'])");
	same("cat <<'EOF'\n$HOME\nEOF", "(cmd cat 0<<EOF['$HOME\\n'])");
	same("cat <<-EOF\n\tx\n\tEOF\n", "(cmd cat 0<<-EOF['x\\n'])");
	same("cat <<A <<B; echo c\na\nA\nb\nB\necho d",
	     "(seq (cmd cat 0<<A['a\\n'] 0<<B['b\\n']) (cmd echo c) (cmd echo d))");
	same("x=$(cat <<E\nin\nE\n)", "(assign x=$((cmd cat 0<<E['in\\n'])))");
	same("> f", "(cmd 1>f)");
}

static void compound(void) {
	same("{ a; b } > out.txt", "(block (seq (cmd a) (cmd b)) 1>out.txt)");
	same("{ echo a; }", "(block (cmd echo a))");
	same("{ echo a}b }", "(block (cmd echo a}b))");
	same("(cd src && ls)", "(sub (and (cmd cd src) (cmd ls)))");
	same("false || { echo failed >&2; exit 1; }",
	     "(or (cmd false) (block (seq (cmd echo failed 1>&2) (cmd exit 1))))");
	same("if test -f x { a } else if b { c } else { d }",
	     "(if (cmd test -f x) (block (cmd a)) (if (cmd b) (block (cmd c)) "
	     "(block (cmd d))))");
	same("if a {\n b\n}\nelse {\n c\n}\nd",
	     "(seq (if (cmd a) (block (cmd b)) (block (cmd c))) (cmd d))");
	same("if a { b }\nc", "(seq (if (cmd a) (block (cmd b))) (cmd c))");
	same("if ! grep -q x f { y }",
	     "(if (not (cmd grep -q x f)) (block (cmd y)))");
	same("for f in *.png { convert $f }",
	     "(for f [*.png] (block (cmd convert $f)))");
	same("for i = 0; i < n; i++ { echo $i }",
	     "(cfor \"i = 0\" \"i < n\" \"i++\" (block (cmd echo $i)))");
	same("while read l { echo $l }",
	     "(while (cmd read l) (block (cmd echo $l)))");
	same("switch $x { case a b { echo ab } case * { echo other } }",
	     "(switch $x (case [a b] (block (cmd echo ab))) (case [*] (block (cmd "
	     "echo other))))");
	same("switch $x {\ncase a {\n  y\n}\n}",
	     "(switch $x (case [a] (block (cmd y))))");
	same("fn greet name { echo hi $name }",
	     "(fn greet [name] (block (cmd echo hi $name)))");
	same("deactivate () {\n  unset X\n}",
	     "(fn deactivate() [] (block (cmd unset X)))");
	same("{ a } > f; b", "(seq (block (cmd a) 1>f) (cmd b))");
}

static void assigns(void) {
	same("x = a b", "(assign x = a b)");
	same("x =", "(assign x =)");
	same("x=a", "(assign x=a)");
	same("x=", "(assign x=)");
	same("x=''", "(assign x='')");
	same("A=1 B=2", "(assign A=1 B=2)");
	same("LANG=C sort f", "(cmd LANG=C sort f)");
	same("let n = 1", "(let n = 1)");
	same("let x=1", "(let x=1)");
	same("export EDITOR = icevim", "(export EDITOR = icevim)");
	same("export A=1 B=2", "(export A=1 B=2)");
	same("export A", "(cmd export A)");
	same("export PATH=\"$HOME/bin:$PATH\"",
	     "(export PATH=\"$HOME'/bin:'$PATH\")");
	same("x=$(cmd) 2>/dev/null", "(assign x=$((cmd cmd)) 2>/dev/null)");
	same("alias ll='ls -alF'", "(cmd alias ll='ls -alF')");
	same("[ \"$a\" = b ]", "(cmd [ \"$a\" = b ])");
}

static void errors(void) {
	error("if ls; then ls; fi", 1, 6, 0, "unexpected ';'");
	error("for f in *.txt; do mv; done", 1, 15, 0, "unexpected ';'");
	error("then", 1, 1, 0, "then is not hermit");
	error("[[ -n x ]]", 1, 1, 0, "[[ is not hermit");
	error("case x in", 1, 1, 0, "case is not hermit");
	error("function f { }", 1, 1, 0, "function is not hermit");
	error("diff <(a) <(b)", 1, 6, 0, "process substitution");
	error("a |& b", 1, 3, 0, "|& is bash");
	error("echo \"${f// /_}\"", 1, 7, 0, "bash form");
	error("echo ${x:1}", 1, 6, 0, "bash form");
	error(": $'x'", 1, 3, 0, "bash quote");
	error("a ;; b", 1, 3, 0, ";; belongs to case");
	error("}", 1, 1, 0, "unexpected '}'");
	error("a )", 1, 3, 0, "unexpected ')'");
	error("echo (x)", 1, 7, 0, "name() { … }");
	error("ls x(h)", 1, 5, 0, "unexpected '('");
	error("chsh -s <shell> <user_name>", 1, 17, 0, "needs a file");
	error("((i++))", 1, 1, 0, "(( )) is bash");
	error("echo ${", 1, 6, 1, "${ without its }");
	error("echo ${x:", 1, 6, 1, "${ without its }");
	error("echo 'abc", 1, 6, 1, "' without its closing '");
	error("echo \"abc\n", 1, 6, 1, "\" without its closing \"");
	error("echo `ls", 1, 6, 1, "` without its closing `");
	error("echo $(ls", 1, 10, 1, "unexpected end of input");
	error("echo $((1 +", 1, 6, 1, "$(( without its ))");
	error("if a {", 1, 7, 1, "unexpected end of input");
	error("if a", 1, 5, 1, "unexpected end of input");
	error("a |", 1, 4, 1, "unexpected end of input");
	error("a &&", 1, 5, 1, "unexpected end of input");
	error("{ a", 1, 4, 1, "unexpected end of input");
	error("cat <<EOF\nabc", 1, 5, 1, "here-document without its EOF line");
	error("for i = 0; i < n", 1, 1, 1, "for i = 0; i < n; i++");
	error("echo a 2>&", 1, 8, 1, "descriptor");
	error("if a\n{ b }", 1, 5, 0, "unexpected end of line");
	error("echo ok\n\n  fi", 3, 3, 0, "fi is not hermit");
	error("fn 1x { }", 1, 4, 0, "fn name");
	error("fn f a-b { }", 1, 6, 0, "plain name");
	error("switch x { echo }", 1, 12, 0, "switch value");
	error("cat <<$x\n", 1, 7, 0, "plain text");
	error_n("echo a\0b", 8, 1, 7, 0, "NUL");
}

static void deep(void) {
	char buf[4096];
	size_t n = 0;
	for (int i = 0; i < 300; i++) {
		buf[n++] = '$';
		buf[n++] = '(';
	}
	for (int i = 0; i < 300; i++)
		buf[n++] = ')';
	buf[n] = '\0';
	CHECK(strstr(ast(buf), "too deeply nested") != NULL,
	      "300 nested substitutions stop with an error");
	n = 0;
	for (int i = 0; i < 300; i++) {
		buf[n++] = '{';
		buf[n++] = ' ';
	}
	buf[n] = '\0';
	CHECK(strstr(ast(buf), "too deeply nested") != NULL,
	      "300 nested blocks stop with an error");
	n = 0;
	for (int i = 0; i < 300; i++) {
		memcpy(buf + n, "${x:-", 5);
		n += 5;
	}
	buf[n] = '\0';
	CHECK(strstr(ast(buf), "too deeply nested") != NULL,
	      "300 nested ${ stop with an error");
	static char chain[16384];
	n = 0;
	for (int i = 0; i < 300; i++) {
		memcpy(chain + n, "if a { } else ", 14);
		n += 14;
	}
	memcpy(chain + n, "{ }", 4);
	CHECK(strstr(ast(chain), "too deeply nested") != NULL,
	      "300 chained else if stop with an error");
	static char many[1 << 20];
	n = 0;
	while (n + 16 < sizeof many) {
		memcpy(many + n, "echo a | b && c\n", 16);
		n += 16;
	}
	many[n] = '\0';
	CHECK(strncmp(ast(many), "(seq (and (pipe", 15) == 0,
	      "a megabyte of commands parses");
}

int main(void) {
	arena_init(&ar);
	lists();
	words();
	redirs();
	compound();
	assigns();
	errors();
	deep();
	texts();
	arena_free(&ar);
	return test_summary();
}
