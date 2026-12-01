#!/bin/sh
set -u

here=$(cd "$(dirname "$0")" && pwd)
dash=${DASH:-dash}
hermit=${HERMIT:-}
only=${1:-}
case $hermit in /* | "") ;; *) hermit=$PWD/$hermit ;; esac
rc=0
total=0

STUBS="sudo curl wget xbps-install xbps-query xbps-remove xbps-uhelper xdbg
xgenfstab sv ip chsh passwd docker pyenv uvx git ssh scp jq watch pkg-config
cmake make npm pip llvm-cov ctest file ping systemd-homed"

write_stub() {
	cat >"$1" <<'EOF'
#!/bin/sh
n=${0##*/}
entry=$(
	printf '%s' "$n"
	for a in "$@"; do printf ' [%s]' "$a"; done
	printf '\n'
	env | LC_ALL=C sort | grep -E '^(XBPS_|PYTHON_|JQ_|SYSTEMD_|LLVM_)' |
		sed 's/^/  env /'
	sed 's/^/  in /'
)
printf '%s\n' "$entry" >>"$CORPUS_LOG"
case "$n $*" in
"xbps-query -l")
	printf 'ii bash-5.2.37_1 GNU Bourne Again Shell\n'
	printf 'ii dash-0.5.12_2 POSIX compliant shell\n'
	;;
"xdbg "*) echo bash-dbg ;;
"xbps-uhelper getpkgname "*)
	shift
	for a in "$@"; do echo "${a%-*}"; done
	;;
"pyenv root") echo "$HOME/.pyenv" ;;
"curl "*api.github.com*) echo '  "tag_name": "jq-1.8.1",' ;;
"curl "* | "wget "*) echo 'echo installer ran' ;;
"git fsck"*)
	printf 'unreachable commit 1111111\n'
	printf 'unreachable blob 2222222\n'
	;;
"git branch --show-current") echo main ;;
"git log"*) echo '* abc1234 First commit' ;;
"git diff --name-only"*)
	printf 'plugins/python-build/share/python-build/3.12.0\n'
	printf 'src/main.c\n'
	;;
"xgenfstab"*) echo 'UUID=1234 / ext4 defaults 0 1' ;;
"cmake -E make_directory "*) mkdir -p "$3" ;;
esac
exit 0
EOF
	chmod +x "$1"
}

put() {
	mkdir -p "$(dirname "$1")"
	printf "$2" >"$1"
}

make_fixture() {
	f=$1
	mkdir -p "$f/bin" "$f/home/.pyenv/versions" "$f/work"
	for s in $STUBS; do write_stub "$f/bin/$s"; done
	: >"$f/log"
	w=$f/work
	put "$f/home/.bashrc" 'export X=1\n'
	put "$f/home/check_test_case.sh" 'exit 0\n'
	put "$w/a.txt" 'alpha\nbeta\nalpha\ngamma\n'
	put "$w/b.txt" 'beta\ndelta\n'
	put "$w/notes.txt" 'notes\n'
	put "$w/file.txt" 'hello\n'
	put "$w/in.txt" 'one\r\ntwo\r\n'
	put "$w/data.csv" 'id,name\n1,ana\n2,luis\n3,ana\n'
	put "$w/nums.txt" '3\n1\n2\n'
	put "$w/CTestTestfile.cmake" \
		'add_test(test_alpha "a")\nadd_test(test_beta "b")\n'
	put "$w/package.json" '{"version": "1.2.3"}\n'
	put "$w/fix1.patch" 'patch one\n'
	put "$w/fix2.patch" 'patch two\n'
	put "$w/.env" 'A=1\n#comment\nB=2\n'
	put "$w/requirements.txt" 'requests\n'
	put "$w/package-lock.json" '{}\n'
	put "$w/node_modules/x/index.js" 'x\n'
	put "$w/photo.jpg" 'jpg\n'
	put "$w/icon.png" 'png\n'
	put "$w/core" 'core dump\n'
	put "$w/sub/core" 'core dump\n'
	put "$w/sub/keep~" 'backup\n'
	put "$w/.snapshot/old" 'old\n'
	put "$w/config.h" 'source: foo.c\n'
	put "$w/debug.h" 'nothing\n'
	put "$w/src/main.c" 'int main(void) { return 0; } /* TODO */\n'
	put "$w/src/util.c" 'int util(void) { return 1; }\n'
	put "$w/etc/sv/sshd/run" 'exec sshd -D\n'
	put "$w/etc/sv/dhcpcd/run" 'exec dhcpcd -B\n'
	put "$w/etc/sv/dhcpcd-eth0/run" 'exec dhcpcd -B eth0\n'
	mkdir -p "$w/var/service"
	ln -s ../../etc/sv/dhcpcd "$w/var/service/dhcpcd"
	put "$w/var/db/xbps/keys/60ae0ac6.plist" '<plist/>\n'
	put "$w/configure" '#!/bin/sh\necho "configured $*"\n'
	chmod +x "$w/configure"
	cp "$f/bin/jq" "$w/jq"
	put "$w/.venv/bin/activate" 'deactivate () {
    if [ -n "${_OLD_VIRTUAL_PATH:-}" ] ; then
        PATH="${_OLD_VIRTUAL_PATH:-}"
        export PATH
        unset _OLD_VIRTUAL_PATH
    fi
    unset VIRTUAL_ENV
}
VIRTUAL_ENV="$PWD/.venv"
export VIRTUAL_ENV
_OLD_VIRTUAL_PATH="$PATH"
PATH="$VIRTUAL_ENV/bin:$PATH"
export PATH
hash -r 2> /dev/null
'
}

describe_tree() {
	cd "$1" || return
	find home work | LC_ALL=C sort | while IFS= read -r p; do
		if [ -L "$p" ]; then
			printf 'l %s -> %s\n' "$p" "$(readlink "$p")"
		elif [ -d "$p" ]; then
			printf 'd %s\n' "$p"
		elif [ ! -s "$p" ]; then
			printf 'f %s empty\n' "$p"
		elif grep -qI . "$p"; then
			printf 'f %s %s\n' "$p" "$(sed "s|$1|@|g" "$p" | cksum | cut -d' ' -f1)"
		else
			printf 'b %s\n' "$p"
		fi
	done
}

run_case() {
	shell=$1 case=$2 out=$3
	fix=$(mktemp -d "${TMPDIR:-/tmp}/corpus.XXXXXX") || exit 111
	cp -a "$tmp/fixture/." "$fix/"
	if [ -n "$case" ]; then
		text=$(cat "$case")
	else
		text=true
	fi
	(cd "$fix/work" && exec env -i ${LD_LIBRARY_PATH:+LD_LIBRARY_PATH="$LD_LIBRARY_PATH"} \
		PATH="$fix/bin:/usr/bin:/bin" \
		HOME="$fix/home" USER=tundra LC_ALL=C TZ=UTC TERM=dumb \
		CORPUS_LOG="$fix/log" "$shell" -c "$text") \
		</dev/null >"$fix/stdout" 2>"$fix/stderr"
	st=$?
	{
		echo "status $st"
		echo "-- stdout"
		cat "$fix/stdout"
		echo "-- log"
		cat "$fix/log"
		echo "-- tree"
		describe_tree "$fix"
	} | sed "s|$fix|@|g" >"$out"
	rm -rf "$fix"
}

ref_of() {
	case $1 in
	*.dash) echo "$dash" ;;
	*.bash) echo bash ;;
	esac
}

command -v "$dash" >/dev/null || { echo "corpus: $dash not found" >&2; exit 111; }
command -v bash >/dev/null || { echo "corpus: bash not found" >&2; exit 111; }

tmp=$(mktemp -d "${TMPDIR:-/tmp}/corpus-out.XXXXXX") || exit 111
trap 'rm -rf "$tmp"' EXIT
make_fixture "$tmp/fixture"
run_case "$dash" "" "$tmp/untouched"
sed -i '/^-- tree$/,$!d' "$tmp/untouched"

for c in "$here"/same/* "$here"/reject/* "$here"/differs/*; do
	[ -e "$c" ] || continue
	name=${c#"$here"/}
	case $name in *"$only"*) ;; *) continue ;; esac
	total=$((total + 1))
	ref=$(ref_of "$c")
	run_case "$ref" "$c" "$tmp/a"
	[ -n "${CORPUS_SHOW:-}" ] && { echo "== $name"; cat "$tmp/a"; }
	if [ -z "$hermit" ]; then
		run_case "$ref" "$c" "$tmp/b"
		cmp -s "$tmp/a" "$tmp/b" || {
			echo "FAIL $name: two runs with $ref differ"
			diff "$tmp/a" "$tmp/b" | head -20
			rc=1
		}
		continue
	fi
	run_case "$hermit" "$c" "$tmp/b"
	case $name in
	same/*)
		cmp -s "$tmp/a" "$tmp/b" || {
			echo "FAIL $name: hermit differs from $ref"
			diff "$tmp/a" "$tmp/b" | head -20
			rc=1
		}
		;;
	reject/*)
		sed '/^-- tree$/,$!d' "$tmp/b" >"$tmp/tree"
		if ! head -1 "$tmp/b" | grep -qx 'status 2' ||
			[ "$(sed -n '/^-- stdout$/,/^-- log$/p' "$tmp/b" | wc -l)" -ne 2 ] ||
			[ "$(sed -n '/^-- log$/,/^-- tree$/p' "$tmp/b" | wc -l)" -ne 2 ] ||
			! cmp -s "$tmp/tree" "$tmp/untouched"; then
			echo "FAIL $name: hermit ran something or did not exit 2"
			rc=1
		fi
		;;
	differs/*)
		cmp -s "$tmp/a" "$tmp/b" && {
			echo "FAIL $name: hermit matches $ref"
			rc=1
		}
		;;
	esac
done

echo "corpus: $total cases"
exit $rc
