#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Host tests: tests/run.sh [-v]. SANITIZE= turns the sanitizers off.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
sanitize=${SANITIZE-address,undefined}
clang++ -std=c++20 -O1 -g ${sanitize:+-fsanitize=$sanitize -fno-sanitize-recover=all} -Wall -Wextra -Wno-unused-function -Wno-missing-field-initializers \
    -I "$here/../../BaldurBacklight" -o "$work/dp" "$here/dp_model.cpp"
"$work/dp" "$@"
clang++ -std=c++20 -O2 ${sanitize:+-fsanitize=$sanitize -fno-sanitize-recover=all} -Wall -Wextra -o "$work/fit" "$here/fit.cpp"
"$work/fit" "$@"
clang++ -std=c++20 -O1 -g ${sanitize:+-fsanitize=$sanitize -fno-sanitize-recover=all} -Wall -Wextra -o "$work/wait" "$here/wait.cpp"
"$work/wait"
clang++ -std=c++20 -O1 -g ${sanitize:+-fsanitize=$sanitize -fno-sanitize-recover=all} -Wall -Wextra -o "$work/direct" "$here/direct.cpp"
"$work/direct"
clang++ -std=c++20 -O1 -g ${sanitize:+-fsanitize=$sanitize -fno-sanitize-recover=all} -Wall -Wextra -o "$work/clock" "$here/clock.cpp"
"$work/clock"
