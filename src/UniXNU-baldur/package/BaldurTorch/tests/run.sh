#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Builds and runs the host tests (no tablet, no kernel): tests/run.sh. SHOW=1 prints the driver's log.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=$(mktemp -d "${TMPDIR:-/tmp}/baldur-torch.XXXXXX"); trap 'rm -rf "$out"' EXIT
for h in IOKit/IODeviceMemory.h IOKit/IOKitKeysPrivate.h IOKit/IOLib.h IOKit/IOMessage.h IOKit/IOService.h IOKit/IOUserClient.h IOKit/pwr_mgt/RootDomain.h kern/clock.h kern/thread.h \
         pexpert/pexpert.h sys/sysctl.h; do
    mkdir -p "$out/kernel/$(dirname $h)"; echo '#include "mock_kernel.h"' > "$out/kernel/$h"
done
sanitize=${SANITIZE-address,undefined}
clang++ -std=c++20 -O1 -g ${sanitize:+-fsanitize=$sanitize -fno-sanitize-recover=all} -Wall -Wextra -Wno-unused-parameter -DBALDUR_TORCH_MODEL -I"$out/kernel" -I"$here" \
    -I"$here/../../BaldurQcom" -o "$out/torch" "$here/torch_host.cpp" -x c++ "$here/../../BaldurQcom/PmicBus.c"
"$out/torch"
