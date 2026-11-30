#!/bin/sh
version=$(grep '^version=' metapkg | cut -d= -f2)
fail=0

check() {
	if [ "$1" = "$2" ]; then
		echo "ok - $3"
	else
		echo "not ok - $3 (got '$1', want '$2')"
		fail=1
	fi
}

check "$(./hermit --version)" "tundra-hermit $version" "--version prints the version"
./hermit --help >/dev/null
check $? 0 "--help exits 0"
./hermit -x 2>/dev/null
check $? 2 "an unknown option exits 2"
check "$(./hermit -x 2>&1 >/dev/null | head -1)" \
	"usage: hermit [script [argument...]]" \
	"the usage goes to stderr"
./hermit -c 2>/dev/null
check $? 2 "-c without a command exits 2"
exit $fail
