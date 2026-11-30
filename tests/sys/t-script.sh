#!/bin/sh
fail=0
hermit=$PWD/hermit
tmp=$(mktemp -d "${TMPDIR:-/tmp}/hermit-sys.XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT

check() {
	if [ "$1" = "$2" ]; then
		echo "ok - $3"
	else
		echo "not ok - $3 (got '$1', want '$2')"
		fail=1
	fi
}

printf '#!%s\necho "$0 $1 $#"\n' "$hermit" >"$tmp/args"
chmod +x "$tmp/args"
check "$("$tmp/args" one two)" "$tmp/args one 2" "a #! script gets its name and arguments"

printf '#!%s\necho start\nfalse\necho never\n' "$hermit" >"$tmp/stop"
chmod +x "$tmp/stop"
out=$("$tmp/stop" 2>"$tmp/err")
check "$?:$out" "1:start" "a script stops at the first unchecked failure"
check "$(cat "$tmp/err")" \
	"hermit: $tmp/stop:3:1: stopped: unchecked failure with status 1" \
	"the stop says where"

printf 'false || true\necho goes on\n' >"$tmp/checked"
check "$("$hermit" "$tmp/checked")" "goes on" "|| true lets the script go on"

printf 'echo ran\nif {\n' >"$tmp/broken"
out=$("$hermit" "$tmp/broken" 2>/dev/null)
check "$?:$out" "2:" "a syntax error exits 2 and runs nothing"

"$hermit" "$tmp/missing" 2>/dev/null
check "$?" "1" "a missing script exits 1"

out=$(printf 'echo a\nfalse\necho b\n' | "$hermit" 2>/dev/null)
check "$?:$out" "1:a" "a script on stdin is a script too"

check "$("$hermit" -c 'false; echo $?')" "1" "-c goes on after a failure, like the line"
check "$("$hermit" -c 'echo $0 $argv' name a 'b c')" "name a b c" "-c takes a name and arguments"
check "$("$hermit" -c 'echo "[$undefined]" x$undefined')" "[]" "-c gives an empty list for an undefined variable"
"$hermit" -c 'exit 300'
check "$?" "44" "exit codes wrap at 256"
exit $fail
