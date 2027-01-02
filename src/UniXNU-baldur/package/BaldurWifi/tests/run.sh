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
# Every image is offered to a loader that had its pause and its contexts (core/0009).
mkdir -p "$out/again/src" && cp "$module/src/nw_mhi.c" "$out/again/src/"
patch -s -p1 -d "$out/again" < "$here/../core/0009-contexts-before-every-image.patch"
sed -n '/^void nw_mhi_pre_load/,/^}/p' "$out/again/src/nw_mhi.c" > "$out/again/pre_load.inc"
cc -std=gnu11 $flags $memory -I"$out/again" "$here/image_again.c" -o "$out/again/image_again"
"$out/again/image_again"
# The radio's rest in a sleep of the tablet (core/0007), or off (0008): the lines themselves, with a pretended firmware and link.
mkdir -p "$out/rest" && cp -R "$module/src" "$out/rest/"
grep -v '^#' "$here/../core/series" | while read -r name; do
  grep -q '^+++ b/src/nw_wifi.c' "$here/../core/$name" && patch -s -p1 -d "$out/rest" < "$here/../core/$name" || true; done
sed -n '/^enum { REST_AWAKE/,/^\/\* Returns nonzero while traffic moves/p' "$out/rest/src/nw_wifi.c" | sed '$d' > "$out/rest/rest.inc"
sed -n '/^int nw_wifi_step(void) {/,/== REST_ASLEEP.*) return 0;/p' "$out/rest/src/nw_wifi.c" | sed 1d > "$out/rest/rest_step.inc"
htc=$module/deps/linux/drivers/net/wireless/ath/ath12k
if [ -d "$htc" ]; then
  cp "$htc/htc.c" "$htc/htc.h" "$htc/core.h" "$out/rest/"
  patch -s -p1 -d "$out/rest" < "$here/../ath12k/0014-ath12k-reason-of-a-refused-rest.patch"
  sed -n '/struct completion wakeup_completed;/,/} wow;/p' "$out/rest/core.h" | sed '$d' > "$out/rest/wow_members.inc"
  { grep -E '^#define HTC_MSG_(MESSAGEID|NACK_SUSPEND_REASON)' "$out/rest/htc.h"; sed -n '/^enum ath12k_htc_msg_id {/,/^};/p' "$out/rest/htc.h"; } > "$out/rest/htc_names.inc"
  sed -n '/^static void ath12k_htc_suspend_complete/,/^}/p' "$out/rest/htc.c" > "$out/rest/htc_complete.inc"
  sed -n '/case ATH12K_HTC_MSG_SEND_SUSPEND_COMPLETE:/,/case ATH12K_HTC_MSG_WAKEUP/p' "$out/rest/htc.c" | sed '$d' > "$out/rest/htc_cases.inc"
  cc -std=gnu11 -O1 -g -Wall -Wextra -Werror $memory -I"$out/rest" "$here/radio_rest.c" -o "$out/rest/radio_rest"
  "$out/rest/radio_rest"
else echo "left out: radio_rest.c needs $module/deps"; fi
echo "all host tests passed"
