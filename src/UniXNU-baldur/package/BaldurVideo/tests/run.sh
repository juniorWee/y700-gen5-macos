#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Host tests (macOS, Xcode's clang): package/BaldurVideo/tests/run.sh [name ...]
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
out=${BALDUR_VIDEO_TEST_OUT:-$(mktemp -d)}
mkdir -p "$out/stubs/IOKit" "$out/stubs/libkern" "$out/stubs/kern" "$out/stubs/pexpert" "$out/stubs/sys"
for h in IOKit/IOLib.h IOKit/IOService.h IOKit/IOMemoryDescriptor.h sys/proc.h kern/thread.h kern/clock.h kern/task.h libkern/libkern.h pexpert/pexpert.h; do
  echo '#include "EncHostFixture.h"' > "$out/stubs/$h"
done
flags="-O1 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-unused-const-variable -Wno-deprecated-declarations -fsanitize=address,undefined -fno-sanitize-recover=all"
inc="-I$here -I$here/vt -I$here/support -I$here/../BaldurQcom -I$here/tests"
xcrun clang -std=c11 $flags -I"$here/../BaldurQcom" -c "$here/../BaldurQcom/QcomMdt.c" -o "$out/QcomMdt.o" || exit 1
all="bringup_host direct_host enc_host geometry_host hevc_host hevc_random_access_host irq_host load_host session_host stream_host video_host
 vt_contract_host vt_dec_host_session vt_enc_host vt_enc_host_session vt_host vt_surface_host vt_sync_host vt_user_client_host clip_host service_host"
export BALDUR_VIDEO_FW=${BALDUR_VIDEO_FW:-$here/../../../../local/video-fw/vpu40_2v.mbn}
bad=0
for t in ${@:-$all}; do
  if [ "$t" = clip_host ]; then   # the test clips (userland/build.py) through the driver's parsers
    clips=${BALDUR_VIDEO_CLIPS:-$here/../../../../work/drivers/video/clips}
    ls "$clips"/*.mov >/dev/null 2>&1 || { echo "skip  clip_host: no clips in $clips"; continue; }
    if xcrun clang++ -std=c++20 -fobjc-arc $flags $inc "$here/tests/clip_host.mm" -framework Foundation -framework AVFoundation -framework CoreMedia \
        -o "$out/$t" 2> "$out/$t.build" && "$out/$t" "$clips"/*.mov $(ls "$clips"/*.clip 2>/dev/null) > "$out/$t.log" 2>&1; then echo "ok    $t: $(tail -1 "$out/$t.log")"
    else echo "FAIL  $t (see $out/$t.build and $out/$t.log)"; bad=1; fi
    continue
  fi
  if [ "$t" = service_host ]; then  # the plug-in for programs in a sandbox
    if python3 "$here/tests/$t.py" > "$out/$t.log" 2>&1; then echo "ok    $t: $(tail -1 "$out/$t.log" | cut -c1-120)"; else echo "FAIL  $t (see $out/$t.log)"; bad=1; fi
    continue
  fi
  [ -f "$here/tests/$t.cpp" ] || continue
  std=c++17 extra="" pre=""
  case $t in
    bringup_host|load_host) std=c++20; extra="$out/QcomMdt.o" ;;
    vt_surface_host) pre="-I$out/stubs" ;;
    vt_user_client_host)   # it brings its own kernel along
      own=$out/stubs-user-client; mkdir -p "$own/IOKit" "$own/libkern/c++" "$own/pexpert" "$own/sys" "$own/kern"
      for h in IOKit/IOService.h IOKit/IOUserClient.h IOKit/IOBufferMemoryDescriptor.h IOKit/IOSharedDataQueue.h IOKit/IOLib.h libkern/c++/OSMetaClass.h \
        pexpert/pexpert.h sys/sysctl.h sys/proc.h kern/task.h; do : > "$own/$h"; done
      pre="-I$own" ;;
    vt_enc_host_session) pre="-I$out/stubs"; extra="$here/vt/Sm8750VideoVTEncHost.cpp" ;;
    vt_dec_host_session) pre="-I$out/stubs -DBALDUR_VIDEO_LAST_ANSWERS_MS=2000"; extra="$here/vt/Sm8750VideoVTHost.cpp" ;;
  esac
  if xcrun clang++ -std=$std $flags $pre $inc "$here/tests/$t.cpp" $extra -o "$out/$t" 2> "$out/$t.build" && "$out/$t" > "$out/$t.log" 2>&1; then
    echo "ok    $t: $(tail -1 "$out/$t.log" | cut -c1-120)"
  else
    echo "FAIL  $t (see $out/$t.build and $out/$t.log)"; bad=1
  fi
done
exit $bad
