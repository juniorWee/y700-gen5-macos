#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Host tests: tests/run.sh [-v]. SANITIZE= turns the sanitizers off.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
sanitize=${SANITIZE-address,undefined}
flags=(-O1 -g ${sanitize:+-fsanitize=$sanitize -fno-sanitize-recover=all} -Wall -Wextra -Wno-unused-function -Wno-missing-field-initializers -I "$here/.." -I "$here/../../BaldurQcom")
clang -std=c11 "${flags[@]}" -c -o "$work/rpmh.o" "$here/../../BaldurQcom/QcomRpmh.c"
clang -std=c11 "${flags[@]}" -c -o "$work/pmic.o" "$here/../../BaldurQcom/PmicBus.c"
clang++ -std=c++20 "${flags[@]}" -o "$work/camera" "$here/camera_model.cpp" "$work/rpmh.o" "$work/pmic.o"
"$work/camera" "$@"
clang -std=c11 "${flags[@]}" -I "$here/../extension" -o "$work/isp" "$here/isp_test.c"
"$work/isp" "$@"
clang -fobjc-arc "${flags[@]}" -Wno-deprecated-declarations -I "$here/../extension" -framework CoreMediaIO -framework CoreMedia -framework CoreVideo -framework CoreFoundation \
    -framework Foundation -framework IOKit -framework IOSurface -o "$work/extension" "$here/extension_test.m"
"$work/extension"
