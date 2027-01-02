#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# The storage driver's command path against a model of controller, disk and caches: no tablet, no kernel.   tests/ufs/run.sh
# ShengUfs with this repository's patch: src/ShengUfs beside this folder (tools/setup-sources.sh), or BALDUR_UFS_DIR.
set -e
here=$(cd "$(dirname "$0")" && pwd); ufs=${BALDUR_UFS_DIR:-$here/../../../ShengUfs}
[ -f "$ufs/PinnedMap.h" ] || { echo "no patched ShengUfs in $ufs (tools/setup-sources.sh)"; exit 2; }
out=$(mktemp -d "${TMPDIR:-/tmp}/baldur-ufs.XXXXXX"); trap 'rm -rf "$out"' EXIT
cp "$ufs"/*.h "$out/"
# A small file in many pieces instead of the tablet's own table.
python3 -I - >"$out/PinnedExtentsTable.h" <<'PY'
import random
random.seed(5)
sizes = []
while sum(sizes) < 40000: sizes.append(random.choice([1, 2, 7, 64, 200, 512]))
order = list(range(len(sizes))); random.shuffle(order)
at, where = 3, {}
for i in order: where[i] = at; at += sizes[i] + random.choice([0, 1, 9])
print('#pragma once\n#include <stdint.h>\nstruct PinnedExtent { uint32_t fileBlock, partBlock, blocks; };')
print(f'static constexpr uint32_t kPinnedFileBlocks = {sum(sizes)}U;\nstatic constexpr unsigned kPinnedExtentCount = {len(sizes)}U;')
print('static const PinnedExtent kPinnedExtents[kPinnedExtentCount] = {')
done = 0
for i, n in enumerate(sizes): print(f'  {{ {done}U, {where[i]}U, {n}U }},'); done += n
print('};')
PY
build() {  # build SOURCE FLAGS...
    local source=$1; shift
    xcrun clang++ -std=c++20 -g -Wall -Wno-unused-function -Wno-unused-variable -Wno-unused-const-variable -Wno-switch "$@" -I"$out" -o "$out/${source%.cpp}" "$here/$source"
}
build ufs_model.cpp -O1 -fsanitize=address,undefined
"$out/ufs_model"
# The storage's rest in macOS's sleep (RootRest.h): clocks, power domains and link off and back.
build ufs_rest.cpp -Wextra -O1 -fsanitize=address,undefined
"$out/ufs_rest"
# Error recovery (RootRecover.h). UFS_RUNS: how many of its runs, each with its own faults; ufs_recover SEED repeats one with its log.
build ufs_recover.cpp -O1 -fsanitize=address,undefined
"$out/ufs_recover" 1 60
build ufs_recover.cpp -O2
"$out/ufs_recover" 1 "${UFS_RUNS:-1000}"
