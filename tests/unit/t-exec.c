#include "arena.c"
#include "arith.c"
#include "builtins.c"
#include "exec.c"
#include "expand.c"
#include "jobs.c"
#include "parse.c"
#include "strops.c"
#include "test.h"
#include "trust.c"
#include "vars.c"

extern char **environ;

static char dir[200];

struct result {
	int status;
	char out[16384];
	char err[16384];
};

static void slurp(int fd, char *buf, size_t n) {
	lseek(fd, 0, SEEK_SET);
	ssize_t r = read(fd, buf, n - 1);
	buf[r > 0 ? r : 0] = '\0';
	close(fd);
}

static void exec_text(const char *src, int strict, struct result *r) {
	int mo = memfd_create("out", 0), me = memfd_create("err", 0);
	fflush(NULL);
	pid_t pid = fork();
	if (pid == 0) {
		dup2(mo, STDOUT_FILENO);
		dup2(me, STDERR_FILENO);
		close(mo);
		close(me);
		struct shell s;
		shell_init(&s, environ);
		s.strict = strict;
		s.script = strict ? "t" : NULL;
		int st = shell_run(&s, src, strlen(src));
		shell_free(&s);
		exit(st & 255);
	}
	int ws;
	waitpid(pid, &ws, 0);
	r->status = WIFEXITED(ws) ? WEXITSTATUS(ws) : 128 + WTERMSIG(ws);
	slurp(mo, r->out, sizeof r->out);
	slurp(me, r->err, sizeof r->err);
}

static const char *flat(const char *s) {
	static char buf[512];
	size_t k = 0;
	for (; *s && k + 3 < sizeof buf; s++) {
		if (*s == '\n') {
			buf[k++] = '\\';
			buf[k++] = 'n';
		} else {
			buf[k++] = *s;
		}
	}
	buf[k] = '\0';
	return buf;
}

static void check(const char *src, int strict, const char *out, int status,
                  const char *err) {
	struct result r;
	exec_text(src, strict, &r);
	int ok = r.status == status && strcmp(r.out, out) == 0 &&
	         (err ? strstr(r.err, err) != NULL : r.err[0] == '\0');
	if (ok) {
		test_pass++;
		printf("ok - %s%s\n", strict ? "script: " : "", flat(src));
	} else {
		test_fail++;
		printf("not ok - %s%s\n#   got:  %d [%s] err [%s]\n#   want: %d [%s] "
		       "err [%s]\n",
		       strict ? "script: " : "", flat(src), r.status, r.out, r.err,
		       status, out, err ? err : "");
	}
}

static void line(const char *src, const char *out, int status) {
	check(src, 0, out, status, NULL);
}

static void line_err(const char *src, const char *out, int status,
                     const char *err) {
	check(src, 0, out, status, err);
}

static void script(const char *src, const char *out, int status) {
	check(src, 1, out, status, NULL);
}

static void script_err(const char *src, const char *out, int status,
                       const char *err) {
	check(src, 1, out, status, err);
}

static void t_simple(void) {
	line("echo a b", "a b\n", 0);
	line("x = a 'b c'; printf '[%s]' $x", "[a][b c]", 0);
	line("x =; echo -I$x end", "end\n", 0);
	line("echo $(printf 'a\\nb\\n') | cat", "a b\n", 0);
	line("x = $(printf 'a\\n\\nb'); count $x", "3\n", 0);
	line("x = \"$(printf 'a\\nb')\"; count $x", "1\n", 0);
	line("x=; count $x; y=''; count $y", "0\n1\n", 0);
	line("echo `echo back`", "back\n", 0);
	line("i=5; echo $((i * 2)) {1..3} a{b,c}", "10 1 2 3 ab ac\n", 0);
	line("p='*'; echo $p", "*\n", 0);
	line_err("nosuchcommand-xyz; echo $?", "127\n", 0, "command not found");
	line("echo a $undefined b", "a b\n", 0);
	line("echo ${HOME:+set} ${nope:-def}", "set def\n", 0);
	line("", "", 0);
}

static void t_status(void) {
	line("false; echo $? $status", "1 1\n", 0);
	line("true | false | true; echo $?", "1\n", 0);
	line("yes | head -1; echo $?", "y\n0\n", 0);
	line("! true; echo $?", "1\n", 0);
	line("if false { echo x }; echo $?", "0\n", 0);
	line("false && echo no || echo yes", "yes\n", 0);
	line("sh -c 'exit 7'; echo $?", "7\n", 0);
	line("sh -c 'kill -TERM $$'; echo $?", "143\n", 0);
}

static void t_strict(void) {
	script_err("echo a; false; echo b", "a\n", 1, "t:1:9: stopped");
	script("false || true; echo ok", "ok\n", 0);
	script("if false { echo no } else { echo yes }", "yes\n", 0);
	script("! false; echo ok", "ok\n", 0);
	script("while false { }; echo ok", "ok\n", 0);
	script("fn f { false; echo no }; f || echo caught", "caught\n", 0);
	script_err("fn f { false; echo no }\nf\necho never", "", 1, "t:2:1:");
	script("{ false; echo no } || echo caught", "caught\n", 0);
	script("if { false; true } { echo no } else { echo stopped }", "stopped\n",
	       0);
	script_err("x = $(false); echo no", "", 1, "stopped");
	script("echo $(false) ok", "ok\n", 0);
	script_err("true | false | true; echo no", "", 1, "stopped");
	script_err("echo $undefined", "", 1, "undefined is not set");
	script_err("echo *.nomatch; echo no", "", 1, "no match");
	script_err("cd /nonexistent-dir; echo no", "", 1, "cd:");
	script("for i in 1 2 { false || echo $i }", "1\n2\n", 0);
	script_err("for i in 1 2 { echo $i; false }", "1\n", 1, "stopped");
	script_err("(false); echo no", "", 1, "stopped");
	script("exit 3; echo no", "", 3);
	script("fn f { exit 4 }; f; echo no", "", 4);
	script("true", "", 0);
	script("x = 1\necho ${x}", "1\n", 0);
}

static void t_loops(void) {
	line("for i in a b c { echo $i }", "a\nb\nc\n", 0);
	line("for i = 0; i < 3; i++ { echo -n $i }", "012", 0);
	line("for i in 1 2 3 4 { if test $i = 3 { break }; echo $i }", "1\n2\n", 0);
	line("for i in 1 2 3 { if test $i = 2 { continue }; echo $i }", "1\n3\n",
	     0);
	line("for a in 1 2 { for b in x y { if test $b = y { continue 2 }; "
	     "echo $a$b } }",
	     "1x\n2x\n", 0);
	line("for a in 1 2 { for b in x y { break 2 }; echo no }; echo out",
	     "out\n", 0);
	line("n = 0; while test $n -lt 3 { n = $((n + 1)) }; echo $n", "3\n", 0);
	line("for i = 0; i < 5; i++ { if test $i = 1 { continue }; if test $i = "
	     "3 { break }; echo $i }",
	     "0\n2\n", 0);
	line("switch foo.c { case *.h { echo h } case *.c a { echo c } }", "c\n",
	     0);
	line("switch zz { case a { echo a } }; echo $?", "0\n", 0);
	line_err("x = a b; switch $x { case * { echo y } }", "", 1, "one value");
	line("switch '*' { case '*' { echo star } case * { echo any } }", "star\n",
	     0);
	line_err("break", "", 2, "not in a loop");
	line_err("for i = 0; i <; i++ { }", "", 1, "arithmetic");
}

static void t_scopes(void) {
	line("x = 1; { x = 2; let y = 3 }; echo $x $y", "2\n", 0);
	line("{ z = 5 }; echo \"-$z-\" -$z-", "--\n", 0);
	line("g = G; fn f { echo $g $l }; { let l = L; f }", "G\n", 0);
	line("for x in a { }; count $x", "0\n", 0);
	line("for i = 0; i < 2; i++ { }; count $i", "0\n", 0);
	line("i = 9; for i = 0; i < 2; i++ { }; echo $i", "9\n", 0);
	line("x = 1; (x = 2); echo $x", "1\n", 0);
	line("fn f { x = in }; x = out; f; echo $x", "in\n", 0);
	line("fn f { let x = in }; x = out; f; echo $x", "out\n", 0);
}

static void t_functions(void) {
	line("fn add a b { echo $((a + b)) }; add 2 3", "5\n", 0);
	line("fn f { return 3 }; f; echo $?", "3\n", 0);
	line("greet() { echo \"hi $1\"; }; greet bob", "hi bob\n", 0);
	line("fn f { echo $# $argv[2] $@ }; f a b c", "3 b a b c\n", 0);
	line("fn f p q { count $p $q }; f one", "1\n", 0);
	line("fn fact n { if test $n -le 1 { echo 1 } else { echo $((n * "
	     "$(fact $((n - 1))))) } }; fact 5",
	     "120\n", 0);
	line_err("fn r { r }; r", "", 1, "nested too deeply");
	line("fn f { echo out; echo err >&2 } 2>&1; f | cat", "out\nerr\n", 0);
	line("fn ls { echo mine }; ls; command ls -d /", "mine\n/\n", 0);
	line("fn f { shift; echo $argv }; f a b c", "b c\n", 0);
	line("fn f { for i in 1 2 { return $i } }; f; echo $?", "1\n", 0);
	line_err("return 1", "", 2, "not in a function");
	line("fn f { echo one }; fn f { echo two }; f", "two\n", 0);
	line_err("fn f { echo f }; unset -f f; type f", "", 1, "f: not found");
}

static void t_redirs(void) {
	line("echo hi > f; cat f", "hi\n", 0);
	line("echo a >> f2; echo b >> f2; cat f2", "a\nb\n", 0);
	line("echo in > f3; cat < f3", "in\n", 0);
	line("{ echo a; echo b } > f4; cat f4", "a\nb\n", 0);
	line("echo a > f5; echo b; cat f5", "b\na\n", 0);
	line("sh -c 'echo e >&2' 2>&1 | cat", "e\n", 0);
	line("sh -c 'echo e >&2' err>out | cat", "e\n", 0);
	line("sh -c 'echo o; echo e >&2' &> f6; sort f6", "e\no\n", 0);
	line("sh -c 'echo e >&2' 2> /dev/null; echo $?", "0\n", 0);
	line_err("echo o >&2 2>/dev/null", "", 0, "o\n");
	line("echo o 2>/dev/null >&2", "", 0);
	line("x = v; cat <<EOF\n$x and $(echo sub)\n\\$x\nEOF", "v and sub\n$x\n",
	     0);
	line("cat <<'EOF'\n$x `no`\nEOF", "$x `no`\n", 0);
	line("cat <<-EOF\n\tindented\n\tEOF", "indented\n", 0);
	line("cat <<< \"a b\"", "a b\n", 0);
	line("read x <<< 'one two'; echo $x", "one two\n", 0);
	line("exec 3> f7; echo hi >&3; exec 3>&-; cat f7", "hi\n", 0);
	line("printf '1\\n2\\n' > f8; while read l { echo \"<$l>\" } < f8",
	     "<1>\n<2>\n", 0);
	line("x=$(cat nope-file) 2>/dev/null; echo $?", "1\n", 0);
	line_err("echo x > /nonexistent-dir/f; echo $?", "1\n", 0, "No such file");
	line_err("echo x 12> f9", "", 1, "0 to 9");
	line_err("echo x >&7", "", 1, "bad file descriptor");
	line_err("x = a b; echo > $x", "", 1, "one file");
	line("echo x > f10 > f11; cat f10 f11", "x\n", 0);
	line("cat < /dev/null > f12 && cat f12", "", 0);
}

static void t_pipes(void) {
	line("printf 'b\\na\\n' | sort | head -1", "a\n", 0);
	line("{ echo a; echo b } | sort -r", "b\na\n", 0);
	line("echo hi | read x; count $x", "0\n", 0);
	line("echo hi | { read x; echo $x }", "hi\n", 0);
	line("fn up { tr a-z A-Z }; echo hey | up | cat", "HEY\n", 0);
	line("(cd / && pwd)", "/\n", 0);
	line("(exit 3); echo $?", "3\n", 0);
	line("(echo sub) > f13; cat f13", "sub\n", 0);
}

static void t_background(void) {
	line("sleep 0 & wait; echo done", "done\n", 0);
	line("sh -c 'exit 5' & wait $!; echo $?", "5\n", 0);
	line("echo lost &detach; sleep 0.2", "", 0);
	line("echo kept > f14 &detach; sleep 0.2; cat f14", "kept\n", 0);
	line("sh -c 'ps -o sid= -p $$' > f15 &detach; sleep 0.3; "
	     "test $(cat f15) != $(ps -o sid= -p $$) && echo own",
	     "own\n", 0);
	line("cat & wait", "", 0);
}

static void t_builtins(void) {
	char want[512];
	snprintf(want, sizeof want, "%s/l\n%s\n", dir, dir);
	line("mkdir -p a/b; ln -sfn a/b l; cd l; pwd; cd ..; pwd", want, 0);
	snprintf(want, sizeof want, "%s\n", dir);
	line("cd /; cd -", want, 0);
	snprintf(want, sizeof want, "%s/a/b\n", dir);
	line("cd l; pwd -P", want, 0);
	line("cd /tmp; echo $PWD", "/tmp\n", 0);
	line_err("cd nope-dir", "", 1, "nope-dir");
	line_err("cd a b", "", 2, "too many");
	line("echo -n a; echo -e 'b\\tc'; echo -E 'd\\te'; echo -nx",
	     "ab\tc\nd\\te\n-nx\n", 0);
	line("echo -e 'a\\cb'; echo z", "az\n", 0);
	line("export FOO = bar; sh -c 'echo $FOO'", "bar\n", 0);
	line("FOO = x; sh -c 'echo ${FOO:-unset}'", "unset\n", 0);
	line("FOO = x; export FOO; sh -c 'echo $FOO'", "x\n", 0);
	line("export L = a b; sh -c 'echo $L'", "a b\n", 0);
	line("export E=1 F=2; sh -c 'echo $E$F'", "12\n", 0);
	line("FOO=1 sh -c 'echo $FOO'; echo ${FOO:-none}", "1\nnone\n", 0);
	line("fn f { sh -c 'echo $V' }; V=7 f", "7\n", 0);
	line("V=1 W=2 env | grep '^[VW]=' | sort", "V=1\nW=2\n", 0);
	line("x = 1; unset x; echo ${x:-gone}", "gone\n", 0);
	line("eval 'echo $((1+2))'", "3\n", 0);
	line("eval 'fn g { echo G }'; g", "G\n", 0);
	line_err("eval 'if'", "", 2, "");
	line("printf 'fn h { echo H }\\necho sourced $1\\n' > s1; source s1 "
	     "arg; h",
	     "sourced arg\nH\n", 0);
	line("printf 'echo a\\nreturn 4\\necho b\\n' > s2; . s2; echo $?", "a\n4\n",
	     0);
	line_err("source nope-file", "", 1, "nope-file");
	line("command -v echo cd", "echo\ncd\n", 0);
	line("type cd", "cd is a builtin\n", 0);
	line("fn f { }; type f", "f is a function\n", 0);
	line("command -v nosuch-xyz; echo $?", "1\n", 0);
	line("builtin echo x", "x\n", 0);
	line("printf 'a b  c \\n' | { read x y; echo \"$x|$y|\" }", "a|b  c|\n", 0);
	line("printf ' keep  ' | { read l; echo \"[$l]\" }", "[ keep  ]\n", 0);
	line("read x < /dev/null; echo $?", "1\n", 0);
	line("IFS=, read a <<< 'p,q'; echo $a", "p,q\n", 0);
	line_err("kill -9; echo $?", "2\n", 0, "usage");
	line("kill -l 9; kill -0 $$; echo $?", "KILL\n0\n", 0);
	line("alias ll='ls -l'; alias ll", "alias ll='ls -l'\n", 0);
	line("umask 027; umask", "0027\n", 0);
	line("string upper abc; echo a,b | string split ,", "ABC\na\nb\n", 0);
	line("count a b c; x =; count $x", "3\n0\n", 0);
	line(": && true && echo ok", "ok\n", 0);
	line("exit 3; echo no", "", 3);
	line("false; exit", "", 1);
	line("export | grep -c '^PWD='", "1\n", 0);
}

static void t_external(void) {
	line("printf 'echo from sh\\n' > s3; chmod +x s3; ./s3", "from sh\n", 0);
	line_err("printf 'x' > s4; chmod -x s4; ./s4; echo $?", "126\n", 0,
	         "Permission denied");
	line_err("./nope-file; echo $?", "127\n", 0, "No such file");
	line_err("PATH = /nonexistent; ls; echo $?", "127\n", 0, "not found");
	line("sh -c 'echo $0 $1' zero one", "zero one\n", 0);
}

static void t_errors(void) {
	line_err("echo $((1 +))", "", 1, "1:6:");
	line_err("echo 'unterminated", "", 2, "1:6:");
	line_err("status = 1", "", 1, "cannot assign to status");
}

int main(void) {
	snprintf(dir, sizeof dir, "%s/hermit-exec.XXXXXX",
	         getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
	if (!mkdtemp(dir) || chdir(dir) < 0) {
		perror("mkdtemp error");
		return 1;
	}
	unsetenv("PWD");
	t_simple();
	t_status();
	t_strict();
	t_loops();
	t_scopes();
	t_functions();
	t_redirs();
	t_pipes();
	t_background();
	t_builtins();
	t_external();
	t_errors();
	char cmd[300];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
	if (system(cmd) != 0)
		return 1;
	return test_summary();
}
