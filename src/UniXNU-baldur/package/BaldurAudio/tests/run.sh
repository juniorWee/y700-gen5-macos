#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Builds and runs the host tests (no tablet, no kernel): tests/run.sh [PRIVATE]
# PRIVATE (default: the lab's local/audio-fw) holds this tablet's aw882xx_acf.bin and, for the firmware reader, gpt-lun4.bin, modem_a.img,
# modem_b.img and adsp/. What is missing is skipped and said so. KEEP=DIR keeps the test programs in DIR.
# The copies, with the tablet in Android (this only reads): adb exec-out 'su -c "cat /dev/block/by-name/modem_a"' > modem_a.img, the same
# for modem_b, and adb exec-out 'su -c "head -c 65536 /dev/block/sde"' > gpt-lun4.bin. adsp/ holds adsp.* and adsp_dtb.* of /vendor/firmware_mnt/image.
set -eu
here=$(cd "$(dirname "$0")" && pwd); package=$(dirname "$here")
packages=${PACKAGES:-$package/..}; qcom=$packages/BaldurQcom; lab=$packages/../../..       # PACKAGES: for a copy of this package elsewhere
private=${1:-$lab/local/audio-fw}
if [ -n "${KEEP:-}" ]; then out=$KEEP; mkdir -p "$out"; else out=$(mktemp -d "${TMPDIR:-/tmp}/baldur-audio.XXXXXX"); trap 'rm -rf "$out"' EXIT; fi
tuning=$lab/local/audio-tuning     # SpeakerTuning.h of scripts/fit-speaker-tuning.py; tested without it, too
flags="-I$tuning -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -DBALDUR_AUDIO_HOST"
acf=$private/aw882xx_acf.bin

clang $flags -o "$out/pure" "$here/pure_host.c"
"$out/pure" filter
"$out/pure" mic
clang ${flags#-I* } -o "$out/plain" "$here/pure_host.c"
"$out/plain" filter > /dev/null || { "$out/plain" filter; exit 1; }
clang -O2 -Wall -Wextra ${flags%% -O1*} -o "$out/effect" "$here/effect_host.c"
"$out/effect"
clang $flags -O2 -o "$out/effect" "$here/effect_host.c" && "$out/effect" > /dev/null
clang $flags -o "$out/amp" "$here/amp_host.c"
[ -f "$acf" ] || { echo "SKIPPED: everything that needs $acf"; exit 0; }
echo "parameter file: $("$out/pure" acf "$acf" | wc -l | tr -d " ") registers for both amplifiers"
"$out/amp" "$acf" | grep -v '^BALDUR'

for h in IOKit/IOBufferMemoryDescriptor.h IOKit/IODeviceMemory.h IOKit/IOLib.h IOKit/IOLocks.h IOKit/IOMessage.h IOKit/IOService.h IOKit/pwr_mgt/RootDomain.h \
         kern/clock.h kern/thread.h libkern/c++/OSMetaClass.h mach/kmod.h pexpert/pexpert.h IOKit/IOKitKeysPrivate.h IOKit/IOUserClient.h sys/sysctl.h; do
    mkdir -p "$out/kernel/$(dirname $h)"; echo '#include "mock_kernel.h"' > "$out/kernel/$h"
done
sdk=$(xcrun --sdk macosx --show-sdk-path)
clang $flags -fexceptions -I"$package" -c "$here/stream_chips.c" -o "$out/chips.o"
clang $flags -fexceptions -I"$package" -c "$here/stream_codec.c" -o "$out/codec.o"
clang $flags -Wno-unused-but-set-variable -fexceptions -isysroot "$sdk" -I"$packages" -c "$here/stream_hal.c" -o "$out/hal.o"
for f in QcomSmem QcomSmp2p QcomGlink; do clang $flags -fexceptions -c "$qcom/$f.c" -o "$out/$f.o"; done
clang $flags -fexceptions -c "$package/BaldurAudioReach.c" -o "$out/reach.o"
clang++ -std=c++20 $flags -Wno-unused-parameter -Wno-missing-field-initializers -Wno-deprecated-volatile -I"$out/kernel" -I"$here" -I"$package" -I"$qcom" \
    -I"$packages" -c "$here/stream_host.cpp" -o "$out/stream.o"
clang++ -std=c++20 $flags -Wno-unused-parameter -Wno-missing-field-initializers -Wno-deprecated-volatile -I"$out/kernel" -I"$here" -I"$package" -I"$qcom" \
    -I"$packages" -c "$here/stream_mic.cpp" -o "$out/mic.o"
clang++ -std=c++20 $flags -Wno-unused-parameter -Wno-missing-field-initializers -Wno-deprecated-volatile -I"$out/kernel" -I"$here" -I"$package" -I"$qcom" \
    -I"$packages" -c "$here/stream_dp.cpp" -o "$out/dp.o"
clang++ $flags -framework CoreFoundation -framework IOKit -o "$out/stream" "$out/stream.o" "$out/mic.o" "$out/dp.o" "$out/codec.o" "$out/chips.o" "$out/hal.o" "$out/reach.o" \
    "$out/QcomSmem.o" "$out/QcomSmp2p.o" "$out/QcomGlink.o"
"$out/stream" "$acf"

original=$lab/ref/ixame_wuji/package/WujiAudioReach
if [ -f "$original.c" ]; then
    clang $flags "-DORIGINAL=\"$original.h\"" -o "$out/reach" "$here/reach_host.c" "$package/BaldurAudioReach.c" "$original.c"
    "$out/reach"
else
    echo "SKIPPED: packets against the original ($original.c is not there)"
fi
clang $flags -I"$qcom" -o "$out/reach_mic" "$here/reach_mic_host.c" "$package/BaldurAudioReach.c" "$qcom/ShengAudioReach.c" "$qcom/ShengGpr.c"
"$out/reach_mic"
clang $flags -o "$out/reach_dp" "$here/reach_dp_host.c" "$package/BaldurAudioReach.c"
"$out/reach_dp"
clang $flags -I"$qcom" -c "$package/BaldurAudioFirmware.c" -o "$out/firmware.o"
clang++ -std=c++20 $flags -Wno-unused-parameter -Wno-missing-field-initializers -I"$out/kernel" -I"$here" -I"$package" -I"$qcom" \
    -c "$here/pas_host.cpp" -o "$out/pas.o"
for f in QcomRpmh QcomQmp QcomMdt FatVolume; do clang $flags -c "$qcom/$f.c" -o "$out/$f.o"; done
clang++ $flags -o "$out/boot" "$out/pas.o" "$out/firmware.o" "$out/QcomRpmh.o" "$out/QcomQmp.o" "$out/QcomMdt.o" "$out/FatVolume.o"
"$out/boot" rails
if [ -f "$private/modem_b.img" ]; then
    clang $flags -I"$qcom" -o "$out/firmware" "$here/firmware_host.c" "$qcom/FatVolume.c" "$qcom/QcomMdt.c"
    "$out/firmware" "$private/gpt-lun4.bin" "$private/modem_a.img" "$private/modem_b.img" "$private/adsp"
    "$out/boot" "$private/gpt-lun4.bin" "$private/modem_a.img" "$private/modem_b.img" "$private/adsp"
else
    echo "SKIPPED: firmware reader (no copies of the modem partitions in $private)"
fi
echo "all tests passed"
