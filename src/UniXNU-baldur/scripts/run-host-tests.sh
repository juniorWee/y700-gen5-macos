#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Every package's host tests on this Mac: no tablet, no kernel.   scripts/run-host-tests.sh [PART OF A NAME]
# Exit code 1 if a test failed, 2 if no test matches the filter. Skipped tests still match.
# Tests that need files of the tablet (local/, see tools/pull-firmware.sh) leave out that part and say so.
set -u
cd "$(dirname "$0")/.." || exit 1
only=${1:-}; lab=$PWD/../..; out=$(mktemp -d "${TMPDIR:-/tmp}/baldur-tests.XXXXXX"); trap 'rm -rf "$out"' EXIT
export TMPDIR=$out; bad=0; good=0; left=0
desk=package/BaldurDesktop; panel=package/BaldurGopDisplay
c="xcrun clang -Wall -Wextra -fsanitize=address,undefined"; cpp="xcrun clang++ -std=c++20 -O1 -Wall -Wextra -fsanitize=address,undefined"

result() {                                                      # NAME CODE SECONDS
    if [ "$2" = 0 ]; then good=$((good + 1)); printf 'ok      %-40s %3s s\n' "$1" "$3"
    else bad=$((bad + 1)); printf 'FAILED  %-40s\n' "$1"; tail -15 "$out/log" | cut -c1-220 | sed 's/^/        /'; fi
}
wanted() { case $1 in *"$only"*) return 0;; *) return 1;; esac; }
runner() {                                                      # PACKAGE: it has a run.sh of its own
    wanted "$1/run.sh" || return 0
    local from=$SECONDS code again=; bash "package/$1/tests/run.sh" >"$out/log" 2>&1; code=$?
    if [ $code != 0 ]; then                                     # some keep time with the clock on the wall: a busy Mac can be late
        again=" (at the second try)"; bash "package/$1/tests/run.sh" >"$out/log" 2>&1; code=$?
    fi
    result "$1/run.sh$again" $code $((SECONDS - from))
}
one() {                                                         # NAME "COMPILER WITH FLAGS AND FILES" [ARGUMENTS]
    local name=$1 build=$2 from=$SECONDS code; shift 2
    wanted "$name" || return 0
    $build -o "$out/test" >"$out/log" 2>&1 && "$out/test" "$@" >>"$out/log" 2>&1; code=$?
    result "$name" $code $((SECONDS - from)); rm -rf "$out/test" "$out/test.dSYM"
}
skip() { wanted "$1" || return 0; left=$((left + 1)); printf 'left    %-40s %s\n' "$1" "$2"; }

for p in BaldurAudio BaldurBluetooth BaldurCamera BaldurDp BaldurHaptics BaldurSd BaldurSensors BaldurVideo; do runner $p; done
if [ -d "${BALDUR_ATH12K_DIR:-$lab/work/drivers/wifi/Ath12kWifi}" ]; then runner BaldurWifi; else skip BaldurWifi/run.sh "needs tools/setup-sources.sh"; fi

for t in link_rest endpoint_state; do one BaldurWifi/$t "$cpp package/BaldurWifi/tests/$t.cpp"; done
one BaldurWifi/link_off "$cpp -Ipackage/BaldurQcom package/BaldurWifi/tests/link_off.cpp -x c++ package/BaldurQcom/ClockVotes.c"
if [ -f "${BALDUR_UFS_DIR:-$lab/src/ShengUfs}/PinnedMap.h" ]; then
    if wanted ufs/run.sh; then from=$SECONDS; bash tests/ufs/run.sh >"$out/log" 2>&1; result ufs/run.sh $? $((SECONDS - from)); fi
else skip ufs/run.sh "needs tools/setup-sources.sh"; fi
one BaldurBacklight/backlight_host "$cpp package/BaldurBacklight/tests/backlight_host.cpp"
one BaldurClock/clock_host "$c package/BaldurClock/tests/clock_host.c"
for t in swap_kind panel_color panel_night panel_timing quiet_bar panel_pace panel_tiles panel_turn panel_lift panel_sleep; do one BaldurGopDisplay/$t "$cpp -I$panel $panel/tests/$t.cpp"; done
one BaldurGopDisplay/panel_turn_ways "$cpp -I$panel/tests/stub $panel/tests/panel_turn_ways.cpp"
one BaldurGopDisplay/panel_scan "$cpp -O1 -Wno-bitwise-op-parentheses -Wno-missing-field-initializers -I$panel/tests/stub_scan -I$panel -Ipackage/BaldurQcom $panel/tests/panel_scan.cpp -x c++ package/BaldurQcom/QcomRpmh.c package/BaldurQcom/RpmhTurn.c package/BaldurQcom/PmicBus.c"
for n in "" 0 1; do one "BaldurGopDisplay/panel_lift_node${n:+-$n}" "$cpp -I$panel/tests/stub_lift $panel/tests/panel_lift_node.cpp" $n; done    # as baldur-osk-lift
one BaldurGopDisplay/panel_hold "$cpp -DBALDUR_HOLD_API -I$panel/tests/stub_hold $panel/tests/panel_hold.cpp"
one BaldurIdle/idle_policy "$cpp -Ipackage/BaldurIdle package/BaldurIdle/tests/idle_policy.cpp"
one BaldurIdle/sleep_requests "$cpp -Ipackage/BaldurIdle -Ipackage/BaldurQcom package/BaldurIdle/tests/sleep_requests.cpp -x c++ package/BaldurQcom/QcomRpmh.c"
one BaldurIdle/sleep_kept "$cpp package/BaldurIdle/tests/sleep_kept.cpp"
for t in last_clocks wake_probe sleep_daily sleep_weight wake_date overslept woke wake_line; do one BaldurIdle/$t "$cpp -Ipackage/BaldurIdle package/BaldurIdle/tests/$t.cpp"; done
one BaldurIdle/wakers "$cpp -pthread -Ipackage/BaldurIdle package/BaldurIdle/tests/wakers.cpp"
for t in sleep_steps sleep_lists; do one BaldurIdle/$t "$cpp -Ipackage/BaldurIdle -Ipackage/BaldurQcom package/BaldurIdle/tests/$t.cpp -x c++ package/BaldurQcom/QcomRpmh.c"; done
one BaldurIdle/chip_depth "$cpp -Ipackage/BaldurIdle -Ipackage/BaldurQcom package/BaldurIdle/tests/chip_depth.cpp -x c++ -Wno-missing-field-initializers package/BaldurQcom/QcomSmem.c"
if wanted BaldurIdle/sleep_wait; then
    from=$SECONDS; python3 -I package/BaldurIdle/tests/sleep_wait.py >"$out/log" 2>&1; result BaldurIdle/sleep_wait $? $((SECONDS - from))
fi
one BaldurLab/next_start "$cpp -Ipackage/BaldurLab package/BaldurLab/tests/next_start.cpp"
one BaldurPlatform/power_key "$cpp -Ipackage/BaldurPlatform package/BaldurPlatform/tests/power_key.cpp"
one BaldurPlatform/key_combo "$cpp -Ipackage/BaldurPlatform package/BaldurPlatform/tests/key_combo.cpp"
one BaldurPlatform/pon_log "$cpp -Ipackage/BaldurPlatform package/BaldurPlatform/tests/pon_log.cpp"
one BaldurPlatform/charge_heat "$cpp -Ipackage/BaldurPlatform package/BaldurPlatform/tests/charge_heat.cpp"
one BaldurPlatform/typec_look "$cpp -DBALDUR_TYPEC_MODEL -Ipackage/BaldurPlatform package/BaldurPlatform/tests/typec_look.cpp"
one BaldurPlatform/patience "$cpp -Ipackage/BaldurPlatform package/BaldurPlatform/tests/patience.cpp"
one BaldurPlatform/last_words "$cpp -Ipackage/BaldurPlatform package/BaldurPlatform/tests/last_words.cpp"
one BaldurPlatform/away "$cpp package/BaldurPlatform/tests/away.cpp"
one BaldurPlatform/screen "$cpp -Ipackage/BaldurPlatform/tests/stub_screen -Ipackage/BaldurPlatform package/BaldurPlatform/tests/screen.cpp package/BaldurPlatform/BaldurScreen.cpp $panel/MacDisplayPower.cpp"
one BaldurPlatform/goodbye "$c -std=gnu11 -Ipackage/BaldurQcom package/BaldurPlatform/tests/goodbye.c package/BaldurQcom/QcomGlink.c"
for t in load_policy memory_policy bandwidth_counter llcc_slices more_pages; do one BaldurPower/$t "$cpp -Ipackage/BaldurPower package/BaldurPower/tests/$t.cpp"; done
# the processors' temperature rule itself, cut out of the driver, beside what counts its drops to level 1
mkdir -p "$out/heat"; sed -n '/^constexpr int kNoTemp = /p;/^constexpr int kWarmBattery = /p;/^constexpr uint32_t kSaving\[2\] = /p' package/BaldurPower/BaldurCpuFreq.cpp >"$out/heat/heat_names.inc"
{ echo '        for (unsigned d = 0; d < 2; ++d) {'; sed -n '/^            const int t = hottest(d);/,/^            gHeat\.look(/p' package/BaldurPower/BaldurCpuFreq.cpp; echo '        }'; } >"$out/heat/heat_rule.inc"
one BaldurPower/heat_count "$cpp -I$out/heat package/BaldurPower/tests/heat_count.cpp"
# baldur-more-memory's ranges and owners: the header that the kernel patch makes
sed -n '/^+++ b\/osfmk\/arm64\/baldur_more_memory.h/,/^--- /p' patches/xnu-12377/0135-baldur-more-memory.patch | sed -n 's/^+//p' | sed 1d >"$out/baldur_more_memory.h"
one BaldurPower/more_memory "$c -I$out package/BaldurPower/tests/more_memory.c"
one BaldurTouch/touch_latch "$cpp package/BaldurTouch/tests/touch_latch.cpp"
one BaldurTouch/touch_health "$cpp package/BaldurTouch/tests/touch_health.cpp"
one BaldurTouch/pen_report "$cpp package/BaldurTouch/tests/pen_report.cpp"
one BaldurTouch/mouse_play "$cpp package/BaldurTouch/tests/mouse_play.cpp"
one BaldurTouch/pointer_smooth "$cpp package/BaldurTouch/tests/pointer_smooth.cpp"
firmware=$(ls "$lab"/local/touch-fw/*.bin 2>/dev/null | head -1)
if [ -n "$firmware" ]; then
    xcrun clang -c -Wall -Wextra package/BaldurTouch/BaldurNvtProtocol.c -o "$out/nvt.o" &&
        one BaldurTouch/touch_host "$cpp package/BaldurTouch/tests/touch_host.cpp $out/nvt.o" "$firmware"
else skip BaldurTouch/touch_host "needs local/touch-fw"; fi
one BaldurUsb/usb_model "$cpp -DBALDUR_USB_MODEL -Ipackage/BaldurUsb package/BaldurUsb/tests/usb_model.cpp"
if wanted BaldurUsb/sleeps; then
    from=$SECONDS; bash package/BaldurUsb/tests/sleeps.sh >"$out/log" 2>&1; result BaldurUsb/sleeps $? $((SECONDS - from))
fi
one BaldurQcom/plain_io "xcrun clang++ -std=c++20 -O2 -arch arm64 -Wall -Wextra package/BaldurQcom/tests/plain_io.cpp"    # it reads its own code: no sanitizer in it
one BaldurQcom/shared_requests "$c -std=c11 -Ipackage/BaldurQcom package/BaldurQcom/tests/shared_requests.c package/BaldurQcom/RpmhTurn.c"
one BaldurQcom/scmi "$cpp -Ipackage/BaldurQcom package/BaldurQcom/tests/scmi.cpp"
one BaldurQcom/pmic_bus "$cpp -Ipackage/BaldurQcom package/BaldurQcom/tests/pmic_bus.cpp -x c++ package/BaldurQcom/PmicBus.c"
one BaldurQcom/clock_votes "$cpp -Ipackage/BaldurQcom package/BaldurQcom/tests/clock_votes.cpp -x c++ package/BaldurQcom/ClockVotes.c"
one BaldurQcom/pmic_pin "$cpp -Ipackage/BaldurQcom package/BaldurQcom/tests/pmic_pin.cpp"
one adreno840/gpu_turn_packets "$cpp package/adreno840/tests/gpu_turn_packets.cpp"
one adreno840/gpu_thermal "$cpp package/adreno840/tests/gpu_thermal.cpp"
one adreno840/gpu_floor "$cpp package/adreno840/tests/gpu_floor.cpp"
one adreno840/dark_rest "$cpp package/adreno840/tests/dark_rest.cpp"
one adreno840/gpu_kept "$cpp package/adreno840/tests/gpu_kept.cpp"
one adreno840/gpu_queue "$cpp package/adreno840/tests/gpu_queue.cpp"
one adreno840/gpu_submit_budget "$cpp package/adreno840/tests/gpu_submit_budget.cpp"
one adreno840/gpu_submit_runtime "$cpp package/adreno840/tests/gpu_submit_runtime.cpp"
one adreno840/driver_lock "$cpp package/adreno840/tests/driver_lock.cpp"
one adreno840/import_steps "$cpp package/adreno840/tests/import_steps.cpp"
skip adreno840/gpu_turn_driver "built on UniXNU's own test, see its first lines"

for t in osk_focus osk_keys osk_room osk_lift; do one BaldurDesktop/$t "$c -I$desk/osk -I$panel $desk/tests/$t.c"; done
one BaldurDesktop/osk_lift_node "$c -fobjc-arc -I$desk/osk -I$panel $desk/tests/osk_lift_node.m -framework Foundation -framework CoreGraphics"
one BaldurDesktop/osk_pinyin "$c -fobjc-arc -I$desk/osk $desk/tests/osk_pinyin.m $desk/osk/BaldurPinyin.m -framework Foundation" "$(mktemp -d)"
for t in pace_stats gpu_times lock_times driver_lock import_steps aim; do one BaldurDesktop/$t "$c -O1 $desk/tests/$t.c"; done
one BaldurDesktop/panel_profile "$c -fobjc-arc -I$desk/menu $desk/tests/panel_profile.m -framework AppKit -framework ColorSync"
one BaldurDesktop/torch_switch "$c -I$desk/menu $desk/tests/torch_switch.c"
one BaldurDesktop/ring_menu "$c -fobjc-arc -I$desk/menu $desk/tests/ring_menu.m -framework Foundation"
one BaldurDesktop/menu_icons "$c -fobjc-arc -I$desk/menu $desk/tests/menu_icons.m -framework AppKit"
one BaldurDesktop/menu_gpu_budget "$c -fobjc-arc -fblocks -I$desk -I$desk/menu -I$panel $desk/tests/menu_gpu_budget.m -framework AppKit -framework ColorSync -framework IOKit -framework CoreGraphics -framework Foundation"
runner BaldurTorch
runner BaldurRing
one BaldurWorkbench/work_math "$c package/BaldurWorkbench/tests/work_math.c"
one BaldurDesktop/rotate_follow "$c -I$desk/rotate $desk/tests/rotate_follow.c -framework CoreFoundation"
one BaldurDesktop/rotated_agent "$c -fobjc-arc -fblocks -I$desk $desk/tests/rotated_agent.m -framework Foundation -framework CoreGraphics -framework IOKit"
if wanted BaldurDesktop/pace_rehearsal; then
    from=$SECONDS; python3 -I $desk/tests/pace_rehearsal.py >"$out/log" 2>&1; result BaldurDesktop/pace_rehearsal $? $((SECONDS - from))
fi
if wanted BaldurDesktop/watch; then
    from=$SECONDS; sh $desk/tests/watch.sh >"$out/log" 2>&1; result BaldurDesktop/watch $? $((SECONDS - from))
fi
if wanted BaldurDesktop/lab_frames; then
    from=$SECONDS; sh $desk/tests/lab_frames.sh >"$out/log" 2>&1; result BaldurDesktop/lab_frames $? $((SECONDS - from))
fi
if wanted BaldurDesktop/lab_readback; then
    from=$SECONDS; sh $desk/tests/lab_readback.sh >"$out/log" 2>&1; result BaldurDesktop/lab_readback $? $((SECONDS - from))
fi
if wanted BaldurDesktop/lab_queue; then
    from=$SECONDS; sh $desk/tests/lab_queue.sh >"$out/log" 2>&1; result BaldurDesktop/lab_queue $? $((SECONDS - from))
fi
skip BaldurDesktop/osk_look "draws pictures to look at, see its first lines"

echo "$good passed, $bad failed, $left left out"
if [ -n "$only" ] && [ "$((good + bad + left))" -eq 0 ]; then
    printf 'No test matched "%s"\n' "$only" >&2
    exit 2
fi
[ $bad = 0 ]
