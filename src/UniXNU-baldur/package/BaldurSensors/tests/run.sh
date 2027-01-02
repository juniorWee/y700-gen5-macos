#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Builds and runs the host tests (no tablet, no kernel, about half a minute): tests/run.sh
# With BALDUR_SENSORS_FW_DIR set the tablet's own files are served as well, otherwise only a small made-up set. SHOW=1 prints the driver's log.
set -eu
here=$(cd "$(dirname "$0")" && pwd); package=$(dirname "$here"); qcom=$package/../BaldurQcom; build=$package/../../scripts/build-baldur-sensors.py
out=$(mktemp -d "${TMPDIR:-/tmp}/baldur-sensors.XXXXXX"); trap 'rm -rf "$out"' EXIT
sanitize=${SANITIZE:-address,undefined}
flags="-O1 -g -fsanitize=$sanitize -fno-sanitize-recover=all -Wall -Wextra"
for h in IOKit/IOBufferMemoryDescriptor.h IOKit/IODeviceMemory.h IOKit/IODeviceTreeSupport.h IOKit/IOLib.h IOKit/IOLocks.h IOKit/IORegistryEntry.h \
         kern/clock.h kern/thread.h pexpert/pexpert.h; do
    mkdir -p "$out/kernel/$(dirname $h)"; echo '#include "mock_kernel.h"' > "$out/kernel/$h"
done
for f in SensorsArena SensorsFixed SensorsPack SensorsPb SensorsRpc SensorsSsc; do clang $flags -Werror -c "$package/$f.c" -o "$out/$f.o"; done
clang $flags -Werror -c "$here/pack_store.c" -o "$out/Sensors-pack.o"
for f in QcomGlink QcomQrtr QcomSmem QcomSmp2p; do clang $flags -c "$qcom/$f.c" -o "$out/$f.o"; done
clang++ -std=c++20 $flags -Werror -I"$qcom" -o "$out/logic" "$here/logic_host.cpp" "$out/SensorsFixed.o" "$out/SensorsPb.o" "$out/SensorsSsc.o"
"$out/logic"
clang++ -std=c++20 $flags -Wno-unused-parameter -Wno-missing-field-initializers -Wno-deprecated-volatile -I"$out/kernel" -I"$here" -I"$package" -I"$package/.." -I"$qcom" \
    -o "$out/whole" "$here/whole_host.cpp" "$out"/Sensors*.o "$out"/Qcom*.o

for h in IOKit/IOLib.h IOKit/IOPlatformExpert.h IOKit/IOService.h kern/clock.h libkern/OSKextLib.h libkern/c++/OSArray.h libkern/c++/OSBoolean.h \
         libkern/c++/OSDictionary.h libkern/c++/OSNumber.h libkern/c++/OSString.h libkern/c++/OSSymbol.h mach/kmod.h pexpert/pexpert.h BaldurLightSlots.h; do
    mkdir -p "$out/light/$(dirname $h)"; echo '#include "mock_light.h"' > "$out/light/$h"
done
clang++ -std=c++20 $flags -Wno-unused-parameter -I"$out/light" -I"$here" -o "$out/lighthost" "$here/light_host.cpp"
for level in 1 2 3 4 "2 wrong" "2 calm"; do "$out/lighthost" $level; done

# Made-up files in the shape the build script wants, and what it must refuse.
fw=$out/fw; mkdir -p "$fw/vendor/etc/sensors/config" "$fw/mnt/vendor/persist/sensors/registry/registry"
BALDUR_SENSORS_FW_DIR=$out/none python3 -B "$build" --pack "$out/none.pack"
if BALDUR_SENSORS_FW_DIR=$fw python3 -B "$build" --pack "$out/bad.pack" 2>"$out/refused"; then echo "an incomplete set was taken"; exit 1; fi
grep -q "not complete, missing: vendor/etc/sensors/config/\*.json, vendor/etc/sensors/sns_reg_config" "$out/refused"
echo '{"made":"up"}' > "$fw/vendor/etc/sensors/config/kaanapali_test_0.json"
echo 'output=/persist/sensors/registry/registry' > "$fw/vendor/etc/sensors/sns_reg_config"
for i in 0 1 2 3 4 5 6 7 8 9; do head -c $((i * 977 + 1)) /dev/zero | tr '\0' "$i" > "$fw/mnt/vendor/persist/sensors/registry/registry/part_$i"; done
mkdir -p "$fw/sys/devices/soc0"; echo 4242 > "$fw/sys/devices/soc0/serial_number"; echo 661 > "$fw/sys/devices/soc0/soc_id"
BALDUR_SENSORS_FW_DIR=$fw python3 -B "$build" --pack "$out/made.pack"
if grep -q serial_number "$out/made.pack"; then echo "the serial number got into the pack"; exit 1; fi
"$out/whole" "$out/made.pack" 0
"$out/whole" "$out/made.pack" 1
"$out/whole" "$out/none.pack" 2
"$out/whole" "$out/made.pack" 2 old
"$out/whole" "$out/made.pack" 2
PORTRAIT=1 "$out/whole" "$out/made.pack" 2
LIGHT=1 "$out/whole" "$out/made.pack" 2
COVER=1 "$out/whole" "$out/made.pack" 2
LIGHT=1 COVER=1 "$out/whole" "$out/made.pack" 2
if [ -n "${BALDUR_SENSORS_FW_DIR:-}" ]; then
    python3 -B "$build" --pack "$out/real.pack"
    "$out/whole" "$out/real.pack" 2
else
    echo "SKIPPED: the tablet's own files (BALDUR_SENSORS_FW_DIR is not set)"
fi
echo "all tests passed"
