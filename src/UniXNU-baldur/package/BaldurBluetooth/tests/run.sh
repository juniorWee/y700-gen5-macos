#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Builds and runs the host tests (macOS on arm64). The first two arguments are private and optional: a dump of the tablet's LUN 4 and a
# folder with copies of its firmware files.
#   run.sh [sde.img bluetooth-fw/]
set -eo pipefail   # bringup_host is shown by its last lines only, and its failure must count
here=$(cd "$(dirname "$0")" && pwd)
out=${BALDUR_BT_TEST_OUT:-$(mktemp -d)}
fakes=$out/fakes
for h in IOKit/IODeviceMemory.h IOKit/IODeviceTreeSupport.h IOKit/IOLib.h IOKit/IOLocks.h IOKit/IOPlatformExpert.h IOKit/IOReturn.h IOKit/IOService.h IOKit/IOKitKeysPrivate.h IOKit/IOUserClient.h \
         libkern/c++/OSData.h kern/clock.h kern/thread.h kern/locks.h kern/sched_prim.h pexpert/pexpert.h miscfs/devfs/devfs.h sys/systm.h sys/conf.h \
         sys/kauth.h sys/proc.h sys/proc_internal.h sys/select.h sys/signalvar.h sys/sysctl.h sys/uio.h sys/vnode.h sys/param.h; do
  mkdir -p "$fakes/$(dirname $h)"
  echo '#include "fake_kernel.h"' > "$fakes/$h"
done
flags="-O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined"
cc -std=c17 $flags "$here/firmware_host.c" "$here/../BtFat.c" "$here/../BtFirmware.c" -o "$out/firmware_host"
c++ -std=c++20 $flags "$here/bringup_host.cpp" -o "$out/bringup_host"
c++ -std=c++20 $flags "$here/shim_host.cpp" -o "$out/shim_host"
# The driver itself: the kernel's calling conventions leave some parameters unused.
kernel="$flags -Wno-unused-parameter -Wno-missing-field-initializers -I$fakes -I$here -I$here/../../BaldurWifi"
cc -std=gnu17 $kernel -Wno-sign-compare -c "$here/../BtTty.c" -o "$out/BtTty.o"
cc -std=gnu17 $kernel -c "$here/../BtDaemons.c" -o "$out/BtDaemons.o"
c++ -std=c++20 $kernel -c "$here/../BaldurBluetooth.cpp" -o "$out/BaldurBluetooth.o"
cc -std=gnu17 $kernel -c "$here/../../BaldurQcom/ClockVotes.c" -o "$out/ClockVotes.o"
c++ -std=c++20 $kernel "$here/driver_host.cpp" "$out/BtTty.o" "$out/BtDaemons.o" "$out/BaldurBluetooth.o" "$out/ClockVotes.o" -o "$out/driver_host"
"$out/firmware_host" "$@"
"$out/bringup_host" ${2:+"$2"} | tail -2
"$out/shim_host"
"$out/driver_host" all
echo "all host tests passed"
