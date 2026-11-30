#!/bin/sh
if HERMIT=./hermit sh tests/corpus/run.sh; then
	echo "ok - the corpus gives the same output as dash and bash"
	exit 0
fi
echo "not ok - the corpus differs"
exit 1
