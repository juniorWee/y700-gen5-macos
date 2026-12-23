#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Builds and runs the host tests of awdl0 (macOS on arm64). BALDUR_ATH12K_DIR: the Ath12kWifi checkout, for its nw_abi.h.
set -e
here=$(cd "$(dirname "$0")" && pwd)
module=${BALDUR_ATH12K_DIR:-$here/../../../../../work/drivers/wifi/Ath12kWifi}
out=${BALDUR_WIFI_TEST_OUT:-$(mktemp -d)}
fakes=$out/fakes
for h in IOKit/IOLib.h IOKit/IOLocks.h IOKit/IOMessage.h IOKit/IOService.h IOKit/IODeviceMemory.h IOKit/pwr_mgt/RootDomain.h net/if.h net/bpf.h \
         net/kpi_interface.h pexpert/pexpert.h sys/kauth.h sys/kern_event.h sys/kpi_mbuf.h sys/kernel_types.h sys/proc.h sys/systm.h; do
  mkdir -p "$fakes/$(dirname $h)"
  echo '#include "fake_kernel.h"' > "$fakes/$h"
done
flags="-O1 -g -Wall -Wextra -Werror -fno-omit-frame-pointer -I$here/.. -I$module/include"
memory="-fsanitize=address,undefined -fno-sanitize-recover=undefined"
c++ -std=c++17 $flags $memory "$here/awdl_requests_host.cpp" -o "$out/awdl_requests_host"
"$out/awdl_requests_host"
for kind in memory threads; do
  [ $kind = memory ] && sanitize=$memory || sanitize=-fsanitize=thread
  c++ -std=c++20 $flags $sanitize -I"$fakes" -I"$here" "$here/awdl_host.cpp" "$here/../BaldurWifiAwdl.cpp" -o "$out/awdl_host_$kind"
  echo "awdl_host, $kind:"
  "$out/awdl_host_$kind"
done
echo "all host tests passed"
