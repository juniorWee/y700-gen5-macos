#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Builds and runs sleeps.cpp: BaldurUsb.cpp itself, its hardware classes replaced (no tablet, no kernel).
set -eu
here=$(cd "$(dirname "$0")" && pwd); package=$(cd "$here/../.." && pwd)
out=$(mktemp -d "${TMPDIR:-/tmp}/baldur-usb-sleeps.XXXXXX"); trap 'rm -rf "$out"' EXIT
mkdir -p "$out/usb" "$out/kernel"
cp "$package"/BaldurUsb/BaldurUsb{.cpp,Plugs.h,Ports.h,Io.h,Board.h,Host.h} "$here"/sleeps{.cpp,_kernel.h} "$out/usb/"
for h in Core Rails Smmu; do echo '#include "sleeps_kernel.h"' > "$out/usb/BaldurUsb$h.h"; done
for h in IOKit/{IOBufferMemoryDescriptor,IOLib,IOMessage,pwr_mgt/RootDomain}.h kern/{clock,thread}.h pexpert/pexpert.h; do
    mkdir -p "$out/kernel/$(dirname "$h")"; echo '#include "sleeps_kernel.h"' > "$out/kernel/$h"
done
xcrun clang++ -std=c++20 -O1 -Wall -Wextra -Wno-unused-function -Wno-missing-field-initializers -fsanitize=undefined -fno-sanitize-recover=all -DBALDUR_USB_MODEL \
    -I"$out/kernel" -I"$out/usb" -o "$out/test" "$out/usb/sleeps.cpp"
"$out/test" 2
"$out/test" 1
