#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Host tests: tests/run.sh [-v] [-s | -t]. All with the address and undefined behaviour sanitizers, the threads once more with the thread
# sanitizer. KEEP=<file> keeps the program.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
qcom="$here/../../BaldurQcom"
build() { # sanitizers, name
    clang -O1 -g -fsanitize="$1" -fno-sanitize-recover=all -I "$qcom" -c -o "$work/rpmh-$2.o" "$qcom/QcomRpmh.c"
    clang -O1 -I "$qcom" -c -o "$work/votes-$2.o" "$qcom/ClockVotes.c"
    clang++ -std=c++20 -O1 -g -fsanitize="$1" -fno-sanitize-recover=all -Wall -Wextra -Wno-unused-function -Wno-missing-field-initializers \
        -Wno-missing-designated-field-initializers -I "$qcom" -o "$work/$2" "$here/sd_test.cpp" "$work/rpmh-$2.o" "$work/votes-$2.o"
}
build address,undefined sd
[ -n "${KEEP:-}" ] && cp "$work/sd" "$KEEP"
"$work/sd" "$@"
build thread sd-threads
"$work/sd-threads" -t
