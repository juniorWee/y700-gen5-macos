#!/bin/sh
# Runs as root (org.unixnu.baldur-lab). When the kernel asks (package/BaldurLab), macOS's own view of itself goes to the log area on UFS,
# where tools/pull-lab.sh finds it from Android. In a test nobody watches (mode > 0) a few apps are opened first: the kernel's pictures of
# the panel then show more than an empty desktop.
PATH=/usr/bin:/bin:/usr/sbin:/sbin
n=0
while [ ! -e /dev/baldurlab.report ]; do
    n=$((n + 1))
    [ "$n" -gt 60 ] && exit 0
    sleep 2
done
exec 3</dev/baldurlab || exit 0
early_told=/private/var/tmp/baldur-early-told      # there once dmesg-early.txt is written: whoever opens the report's device ends the report that is being written
rm -f "$early_told"

limited() {   # seconds, command...: a tool that hangs must not hold up the rest
    seconds=$1
    shift
    "$@" 3<&- &
    child=$!
    (sleep "$seconds"; pkill -9 -P "$child"; kill -9 "$child") >/dev/null 2>&1 3<&- &
    guard=$!
    wait "$child"
    status=$?
    kill "$guard" 2>/dev/null
    return "$status"
}
report() {   # name, seconds, shell command
    { echo "$1"; limited "$2" /bin/sh -c "$3" 2>&1; } >/dev/baldurlab.report
}
console_user() {
    user=$(stat -f %Su /dev/console)
    uid=$(id -u "$user")
    [ "$uid" -ge 500 ]
}

triple() {   # 1: on, as at the start; 2: as macOS decides itself
    notifyutil -s org.baldur.triple "$1" -p org.baldur.triple
    sleep 1
}

desktop_there() {
    n=0
    while ! pgrep -qx Dock; do
        n=$((n + 1))
        [ "$n" -gt 120 ] && return 1
        sleep 2
    done
    sleep 15
}

memory_modes() {   # name of the report
    [ -x /private/var/ngpu/bin/baldur-membench ] && report "$1" 80 'b=/private/var/ngpu/bin/baldur-membench
        was=$(sysctl -n debug.baldur_mem 2>/dev/null) || { $b; exit; }
        for m in 1 2 3; do echo "baldur_mem=$m"; sysctl debug.baldur_mem=$m >/dev/null; sleep 1; $b; done; sysctl debug.baldur_mem=$was'
}

exercise() {
    desktop_there || return
    console_user || return
    # Before anything else opens: how evenly the pictures come while a window's round buttons grow (baldur-pace=1). Times only.
    if [ -c /dev/baldurpace ] && [ -x /private/var/ngpu/bin/baldur-smooth ]; then
        report smooth.txt 45 "launchctl asuser $uid /private/var/ngpu/bin/baldur-smooth --user $uid"
        # Again with one refresh instead of two for every picture of WindowServer (patches/nm/0006).
        triple 2
        report smooth-double.txt 45 "launchctl asuser $uid /private/var/ngpu/bin/baldur-smooth --user $uid"
        triple 1
    fi
    for app in "System Settings" TextEdit Safari Chess; do
        launchctl asuser "$uid" sudo -H -u "$user" open -a "$app"
        sleep 20
        # A window to full screen and back, five times, and Safari's.
        if [ "$app" = Safari ] && [ -c /dev/baldurpace ]; then
            report full.txt 60 "launchctl asuser $uid /private/var/ngpu/bin/baldur-smooth --full 5 --user $uid"
            triple 2
            report full-double.txt 60 "launchctl asuser $uid /private/var/ngpu/bin/baldur-smooth --full 5 --user $uid"
            triple 1
            # Once more with somebody looking over the shoulder of those who work then.
            report full-samples.txt.gz 60 "{ for p in WindowServer Dock; do sample \$p 5 2 -mayDie -file /private/var/tmp/s-\$p.txt >/dev/null 2>&1 & done
                /private/var/ngpu/bin/baldur-threads 5 0 & launchctl asuser $uid /private/var/ngpu/bin/baldur-smooth --full 1 --user $uid; wait
                cat /private/var/tmp/s-*.txt; rm -f /private/var/tmp/s-*.txt; } | gzip -1"
            pkill -x Safari
        fi
    done
    # How fast the processors reach the memory. The same program runs under Android for comparison.
    # With baldur-mem=1 to 3 once without requests for the memory's clock, once following the work and once at the highest.
    memory_modes memory.txt
    # How fast the disk is, whether what was written comes back, and what the storage driver counted (coh=1: without cache maintenance).
    [ -x /private/var/ngpu/bin/baldur-diskbench ] && report disk.txt 90 'sysctl -n debug.baldur_ufs; /private/var/ngpu/bin/baldur-diskbench; sysctl -n debug.baldur_ufs'
    launchctl asuser "$uid" sudo -H -u "$user" afplay -v 0.3 /System/Library/Sounds/Glass.aiff     # the log then has the speakers' figures
    # Dark and lit again, upside down and back: the kernel's log and its pictures say whether that worked.
    launchctl asuser "$uid" sudo -H -u "$user" open -a TextEdit
    sleep 5
    launchctl asuser "$uid" sudo -H -u "$user" notifyutil -p org.baldur.osk.toggle      # the on-screen keyboard, for the pictures
    sleep 6
    # With baldur-portrait=1: once through all directions, long enough in each for a picture (one every ten seconds). Without it this ends at once.
    launchctl asuser "$uid" sudo -H -u "$user" /private/var/ngpu/bin/baldur-rotated --tour 11 >/private/var/tmp/baldur-portrait.txt 2>&1
    launchctl asuser "$uid" sudo -H -u "$user" notifyutil -p org.baldur.osk.room-test    # does a covered window make room, and come back
    sleep 29
    launchctl asuser "$uid" sudo -H -u "$user" notifyutil -p org.baldur.osk.hide
    sleep 2
    # macOS's Night Shift on, as warm as it goes, and off again: what it says, and in the kernel's log what it sends (baldur-night=1).
    night="launchctl asuser $uid sudo -H -u $user /private/var/ngpu/bin/baldur-night"
    [ -x /private/var/ngpu/bin/baldur-night ] &&
        report night.txt 40 "$night status; $night on; $night strength 1; sleep 7; $night status; $night strength 0.5; $night off; sleep 5; $night status"
    for change in "BaldurIdleDark yes" "BaldurIdleDark no" "BaldurTurn 270" "BaldurTurn 90"; do
        launchctl asuser "$uid" sudo -H -u "$user" /Applications/Y700.app/Contents/MacOS/Y700 --tell $change
        sleep 20
    done
    for app in "System Settings" TextEdit Safari Chess; do   # nothing of the test may stay for the next start
        pkill -x "$app"
    done
}

# Pictures for the README, each scene long enough for one (baldur-shots=12). Without Notification Center until the next start: it draws old
# notices and the weather with the name of a place.
showcase() {
    console_user || return
    me="launchctl asuser $uid sudo -H -u $user"
    # macOS does not let its agent go. launchd starts it anew every ten seconds at most, and it needs a moment before it draws.
    busy=/private/var/tmp/baldur-showcase
    : >"$busy"
    while [ -e "$busy" ]; do pkill -9 -x NotificationCenter; sleep 0.2; done &
    sleep 14        # the desktop alone
    $me open "x-apple.systempreferences:com.apple.SystemProfiler.AboutExtension"
    sleep 30
    $me open "x-apple.systempreferences:com.apple.Displays-Settings.extension"
    sleep 26
    pkill -x "System Settings"
    page=/private/var/tmp/y700.txt
    printf 'macOS 27.3\nLenovo Legion Y700 Gen 5\nSnapdragon 8 Elite Gen 5, Adreno 840, 165 Hz\n\n' >"$page"
    chown "$user" "$page"
    $me open -a TextEdit "$page"
    sleep 6
    $me notifyutil -p org.baldur.osk.toggle
    sleep 26
    allowed=off     # the owner's own choice comes back afterwards
    [ "$($me defaults read org.baldur.rotated PortraitAllowed 2>/dev/null)" = 1 ] && allowed=on
    $me /private/var/ngpu/bin/baldur-rotated --portrait on
    $me /private/var/ngpu/bin/baldur-rotated --hold 0
    sleep 28
    $me notifyutil -p org.baldur.osk.hide
    pkill -x TextEdit
    $me open -a "System Settings"
    sleep 26
    $me /private/var/ngpu/bin/baldur-rotated --hold sensor
    sleep 3
    $me /private/var/ngpu/bin/baldur-rotated --portrait "$allowed"
    pkill -x "System Settings"
    rm -f "$busy"
    sleep 5
}

# baldur-lab above 900: the same again and again until the reports are due, with a quiet minute in each round (what fails only now and then, or
# after a part of the chip has slept, needs many tries). One line a round; silent.
note=/private/var/tmp/baldur-soak.txt
soak() {   # seconds of the whole test
    console_user || return
    tell="launchctl asuser $uid sudo -H -u $user /Applications/Y700.app/Contents/MacOS/Y700 --tell"
    round=0
    echo "started" >"$note"
    while [ $(($(date +%s) - started)) -lt $(($1 - 640)) ]; do
        round=$((round + 1))
        smooth=none
        [ -c /dev/baldurpace ] && smooth=$(limited 45 launchctl asuser "$uid" /private/var/ngpu/bin/baldur-smooth --user "$uid" 2>&1 | tail -2 | tr '\n' ' ')
        video=$(limited 60 /private/var/ngpu/bin/baldur-video-test --limit 45 2>&1 | tail -1)
        $tell BaldurIdleDark yes
        sleep 20
        $tell BaldurIdleDark no
        launchctl asuser "$uid" sudo -H -u "$user" open -a Safari
        sleep 15
        limited 60 launchctl asuser "$uid" sudo -H -u "$user" /private/var/ngpu/bin/baldur-rotated --tour 3 >/dev/null 2>&1
        pkill -x Safari
        echo "round $round, $(($(date +%s) - started)) s, load $(sysctl -n vm.loadavg) | $smooth | $video" >>"$note"
        sleep 60
    done
}

collect() {
    [ "$lab" -gt 900 ] && [ "$work" -eq 0 ] && report soak.txt 5 "cat $note"
    report system.txt 20 'uptime; sw_vers; sysctl kern.bootsessionuuid hw.memsize vm.swapusage vm.loadavg kern.boottime kern.bootargs kern.kern_feature_overrides; date; vm_stat; df -h; mount
        pmset -g; pmset -g batt; ifconfig -a; ls -la /Library/GPUBundles /private/var/tmp/NMAdrenoMetal.cache | head -40
        ls -la /System/Library/Frameworks/CoreImage.framework/Versions/A/Headers/CIKernelMetalLib.h
        ls /private/var/tmp/NMAdrenoMetal.cache/air-v3 2>/dev/null | wc -l; launchctl list | grep -v "^-.0"'
    report processes.txt 10 'ps axo pid,ppid,uid,%cpu,%mem,rss,state,etime,time,command'
    report hardware.txt 40 'system_profiler SPDisplaysDataType SPAudioDataType SPUSBDataType SPBluetoothDataType SPPowerDataType SPNetworkDataType'
    report bluetooth.txt 60 '/private/var/ngpu/bin/baldur-bt-status'
    # The on-screen keyboard's choices (Floating, NineKeys, Chinese, Lift) and the kernel's offer of the layer: the lift happens only docked, on the 26 keys,
    # and the owner's own keyboard had neither (28 December, the first attended day109).
    console_user && report keyboard.txt 10 "launchctl asuser $uid sudo -H -u $user defaults read org.baldur.osk; sysctl -b debug.baldur_lift | xxd | head -2"
    report crashes.tar.gz 20 'boot=$(sysctl -n kern.bootsessionuuid)
        find /Library/Logs/DiagnosticReports /Users/*/Library/Logs/DiagnosticReports -name "*.ips" -exec grep -li "$boot" {} + 2>/dev/null |
            head -60 | tar czf - -T - 2>/dev/null'
    [ -e /private/var/tmp/baldur-portrait.txt ] && report portrait.txt 5 'cat /private/var/tmp/baldur-portrait.txt'
    # Everything from here to the log is a test that costs the processor, the GPU or the video decoder for up to three minutes. Somebody using the
    # tablet (no baldur-lab=) got all of it every five minutes, with the flashing window of docs/corner-block.md: now only tests nobody watches do.
    if [ "$lab" -gt 0 ] && [ "$work" -eq 0 ]; then
    report top.txt 20 'top -l 2 -n 30 -s 4 -o cpu -stats pid,command,cpu,time,threads,mem,state'
    report windowserver-sample.txt 40 'sample WindowServer 3 5 -mayDie -file /dev/stdout'
    # What the kernel's own threads do with their time: kernel_task took half a core in log 49.
    report kernel-threads.txt 20 '/private/var/ngpu/bin/baldur-threads 6 0'
    report ioreg.txt.gz 40 'ioreg -lw0 | gzip -1'
    console_user && report colours.txt 15 "launchctl asuser $uid sudo -H -u $user /Applications/Y700.app/Contents/MacOS/Y700 --colours"
    [ -x /private/var/ngpu/bin/baldur-video-test ] && report video.txt 170 '/private/var/ngpu/bin/baldur-video-test --limit 150'
    # Does OpenGL work, and does the GPU do it (baldur-gl=1)? No window; ends by itself within 20 s. The last line is the verdict.
    [ -x /private/var/ngpu/bin/baldur-gl-test ] && console_user &&
        report opengl.txt 30 "launchctl asuser $uid sudo -H -u $user /private/var/ngpu/bin/baldur-gl-test"
    # The same in windows, as games open them: a small one for about two seconds, flashing orange and dark green at the bottom left. Only in tests nobody
    # watches: whoever is at the tablet saw it every five minutes and took it for a fault of the display (docs/corner-block.md).
    [ "$lab" -gt 0 ] && [ -x /private/var/ngpu/bin/baldur-gl-window ] && console_user &&
        report opengl-window.txt 25 "launchctl asuser $uid sudo -H -u $user /private/var/ngpu/bin/baldur-gl-window --colours"
    # Where the time goes when a program works in small steps with the GPU (settings pages, icons, screenshots); only in tests nobody watches. The first
    # picture's colours are too fine for the video decoder, so the processor decodes it, the second one's are not.
    if [ "$lab" -gt 0 ] && [ -x /private/var/ngpu/bin/baldur-steps ] && console_user; then
        steps="launchctl asuser $uid sudo -H -u $user /private/var/ngpu/bin/baldur-steps"
        fine=/System/Library/CoreServices/DefaultDesktop.heic
        coarse="/System/Library/Desktop Pictures/.wallpapers/Sonoma Horizon/Sonoma Horizon.heic"
        report steps.txt 90 "$steps --picture $fine --picture '$coarse' --gpu"
        # And once more with somebody looking over its shoulder; six times, so that it is still at it for the last look.
        # The program's stderr stays inside the braces: outside it would land before the gzip data and the file would not unpack (rounds 116 to 119).
        report steps-samples.txt.gz 90 "{ $steps --picture $fine --picture $fine --picture $fine --picture $fine --picture $fine --picture $fine 2>&1 & sleep 1
            /private/var/ngpu/bin/baldur-threads 3 0
            for p in baldur-steps VTDecoderXPCService; do sample \$p 3 2 -mayDie -file /dev/stdout 2>&1; done; wait; } | gzip -1"
    fi
    # Says whether a place was found and how exactly, never the place. With Location Services off it ends at once.
    [ -x /private/var/ngpu/bin/baldur-location ] && report location.txt 75 '/private/var/ngpu/bin/baldur-location test 60'
    fi
    # The log since the start for the one collection of a test; a slice of six minutes when it is made every five (the whole log was 175 MB after
    # four minutes of day104, and would have been read again and again).
    last=boot
    [ "$lab" -gt 900 ] && last=8m
    [ "$lab" -eq 0 ] && last=6m
    report log.txt.gz 100 "log show --last $last --info --debug --style compact | gzip -1"
    slow_jobs report
}

# With nm-fbf-gmem=5 the Metal plug-in says of every GPU job of 20 ms and more, in every program, which of its passes, draws or copies took the time (docs/slow-gpu-jobs.md).
# Read by work/drivers/slow-jobs/tools/read_slow.py of the lab. WindowServer's lines are in the kernel's log as well (stderr-log=1). Any other image leaves this out.
slow_jobs() {   # report or step
    sysctl -n kern.bootargs | grep -q 'nm-fbf-gmem=5' || return
    $1 slow-jobs.txt 40 "log show --last boot --info --style compact --predicate 'subsystem == \"org.unixnu.nativemetal\" && eventMessage BEGINSWITH \"nmv2-slow\"' | cut -c1-330 | head -4000; echo that was all"
}

# The power key as if held for a while: macOS's window with Restart, Sleep and Shut Down has to come, for the pictures and in
# loginwindow's log. The very last thing, 45 s before the restart: if that window should shut down by itself after a minute, it is too late for it.
power_key() {   # seconds that were left, when
    console_user || return
    left=$(($1 + $2 - $(date +%s)))
    [ "$left" -gt "$1" ] && left=$1
    [ "$left" -gt 45 ] && sleep $((left - 45))
    ms=1500        # with "yes" the window takes longer, and a shorter press would put the system to sleep
    [ "$(sudo -H -u "$user" defaults read com.apple.loginwindow PowerButtonSleepsSystem 2>/dev/null)" = 0 ] || ms=3000
    launchctl asuser "$uid" sudo -H -u "$user" /Applications/Y700.app/Contents/MacOS/Y700 --tell BaldurPowerKey $ms || return
    sleep 4
    report powerkey.txt 25 "echo sleeps the system: \$(sudo -H -u $user defaults read com.apple.loginwindow PowerButtonSleepsSystem)
        log show --last 20s --info --debug --style compact --predicate 'process == \"loginwindow\"' | grep -i 'power.\{0,1\}button'"
}

# The keyboard on the lock screen, instead of the above in the round that takes pictures: one every 72 s then, so there have to be that many.
# Three dots in the password's field: what is typed arrives. The very last thing, too: the screen stays locked.
lock_screen() {   # seconds that were left, when
    console_user || return
    left=$(($1 + $2 - $(date +%s)))
    [ "$left" -gt 110 ] && sleep $((left - 110))
    launchctl asuser "$uid" sudo -H -u "$user" notifyutil -p org.baldur.osk.lock-test
    sleep 14
    report lockscreen.txt 25 "log show --last 25s --info --debug --style compact --predicate 'subsystem == \"org.baldur.osk\"' | tail -20"
}

# What macOS kept of an earlier session, when the log area has been overwritten since: the monitor's driver, what the window server and the settings say
# about displays, and the keyboard (which never logs what is typed). From and to: the two lines of lab-earlier beside this file (BALDUR_LAB_EARLIER).
earlier() {
    when=$(dirname "$0")/lab-earlier
    [ -r "$when" ] || return
    from=$(sed -n 1p "$when") to=$(sed -n 2p "$when")
    span="log show --start '$from' --end '$to' --style compact"
    report earlier-monitor.txt 90 "$span --predicate 'process == \"kernel\" && eventMessage CONTAINS \"BALDUR Dp\"' | tail -c 200000"
    report earlier-keyboard.txt 90 "$span --info --predicate 'subsystem == \"org.baldur.osk\"' | tail -c 100000"
    report earlier-displays.txt.gz 120 "$span --info --predicate '(process == \"WindowServer\" || process CONTAINS \"Display\" || process == \"System Settings\") &&
        (eventMessage CONTAINS[c] \"display\" || eventMessage CONTAINS[c] \"resolution\") && NOT eventMessage CONTAINS[c] \"brightness\"' | tail -c 3000000 | gzip -1"
}

# The keyboard below the lifted picture (docs/baldur-keyboard.md), with taps nobody makes: a tap low in a page of text brings it; a tap on the glass has to
# reach the line that is seen there (the insertion point says so: twice the same number); keys type; its own key changes to the window and back. Every
# state stays long enough for a picture of the panel (baldur-shots=5). The text is ours, and only numbers are reported.
lifted_keyboard() {
    osk="$as_user /private/var/ngpu/bin/baldur-osk"
    text=/private/var/tmp/lift.txt
    says=/private/var/tmp/lift-says.txt
    tap() { echo "tap $1 $2 60" >/dev/baldurpace; sleep "$3"; }
    key() { at=$($osk --where "$1"); [ -n "$at" ] && tap "${at% *}" "${at#* }" "$2"; }      # its place is worked out from the layout, not read from the keyboard
    state() { echo "$1: $($as_user $tool --characters TextEdit)"; }
    i=0; while [ $i -lt 120 ]; do i=$((i + 1)); echo "line $i of a page that is longer than the screen is high"; done >$text
    chmod 666 $text; chown "$user" $text                                    # TextEdit opens no file that is root's (round 128: nothing came up)
    before=$($as_user defaults read org.baldur.osk Lift 2>/dev/null)        # what is chosen here must not stay chosen
    floating=$($as_user defaults read org.baldur.osk Floating 2>/dev/null)  # round 145: the keyboard came floating, as last chosen, and a floating keyboard lifts nothing
    nine=$($as_user defaults read org.baldur.osk NineKeys 2>/dev/null)      # round 148: nine keys in Chinese, as last chosen; the places of --where are the 26 keys' in English
    chinese=$($as_user defaults read org.baldur.osk Chinese 2>/dev/null)
    {
        $osk --lift on
        $osk --float off --nine off --chinese off
        $as_user open -a TextEdit $text
        for i in $(seq 1 30); do [ "$($as_user $tool --characters TextEdit 2>/dev/null)" != "TextEdit does not run" ] && break; sleep 2; done   # its first start compiles shaders
        pgrep -l -x TextEdit || echo 'no TextEdit process'                  # round 140: not found by its name; the tablet's macOS is in Chinese, and the tool now looks at the bundle too
        sleep 3
        $as_user $tool --fill TextEdit
        sleep 2
        state 'opened'
        tap 500 1600 22;    state 'a tap at 500 1600, the keyboard comes'
        tap 500 500 4;      state 'a tap at 500 500 of the glass, another line'
        tap 500 800 4;      state 'at 500 800, with 800 rows of keyboard the same place in the picture as the first'
        key n 1; key i 1; key space 1; key return 3; state 'n, i, space, return'
        key lift 22;        state 'the key on the keyboard: the window makes room'
        key n 1; key i 1; key space 1; key return 3; state 'n, i, space, return'
        key lift 8;         state 'lifted again'
        key hide 8;         state 'hidden'
        dmesg | grep -a 'BALDUR Lift' | tail -40
        log show --last 3m --info --debug --style compact --predicate 'subsystem == "org.baldur.osk"' | tail -60
    } >$says 2>&1
    case $before in 0) $osk --lift off ;; 1) $osk --lift on ;; *) $as_user defaults delete org.baldur.osk Lift ;; esac
    case $floating in 0) $osk --float off ;; 1) $osk --float on ;; *) $as_user defaults delete org.baldur.osk Floating ;; esac
    case $nine in 0) $osk --nine off ;; 1) $osk --nine on ;; *) $as_user defaults delete org.baldur.osk NineKeys ;; esac
    case $chinese in 0) $osk --chinese off ;; 1) $osk --chinese on ;; *) $as_user defaults delete org.baldur.osk Chinese ;; esac
    pkill -x TextEdit
    report lift.txt 10 "cat $says"
    rm -f $says $text
}

# Screens and keys, with a monitor that is only pretended (baldur-dp-pretend=60) and a film of the lock screen: which modes macOS offers and takes, whether
# the page in System Settings changes them, whether the lock screen's keyboard types at all, and what flickers for one picture only.
screens_and_keys() {
    desktop_there && console_user || return
    as_user="launchctl asuser $uid sudo -H -u $user"
    tool=/private/var/ngpu/bin/baldur-screens
    wait=30
    [ "$lab" -eq 620 ] && [ -c /dev/baldurlift ] && [ -c /dev/baldurpace ] && lifted_keyboard && wait=1       # takes longer than the pretended monitor
    for i in $(seq 1 $wait); do [ "$($as_user $tool --list 2>/dev/null | grep -c '^screen')" -ge 2 ] && break; sleep 5; done   # the pretended monitor comes later
    report screens.txt 20 "$as_user $tool --list"
    if [ "$wait" -ne 1 ] || [ "$($as_user $tool --list 2>/dev/null | grep -c '^screen')" -ge 2 ]; then
        report screens-try.txt 90 "$as_user $tool --try"
        report screens-page.txt 110 "$as_user $tool --page 'PRETEND 4K'"
    fi
    report screens-log.txt.gz 60 "log show --last 4m --info --style compact --predicate '(process == \"WindowServer\" && eventMessage CONTAINS \"Display:\") ||
        process CONTAINS \"DisplaysExt\"' | tail -c 2000000 | gzip -1"
    pkill -x 'System Settings'
    echo 'baldur' >/private/var/tmp/keys.txt && chmod 666 /private/var/tmp/keys.txt
    $as_user open -a TextEdit /private/var/tmp/keys.txt
    sleep 8
    report keys.txt 40 "$as_user $tool --characters TextEdit; notifyutil -p org.baldur.osk.keys-test; sleep 2
        ioreg -w0 -l -r -c IOHIDUserDevice | grep -v 'Descriptor\|Elements'; sleep 5; $as_user $tool --characters TextEdit"
    pkill -x TextEdit
    if [ "$lab" -eq 620 ] && [ -c /dev/baldurpace ] && [ -x /private/var/ngpu/bin/baldur-record ]; then     # the real desktop, for the promo
        rm -f /private/var/tmp/anim.mov
        $as_user /private/var/ngpu/bin/baldur-record 45 /private/var/tmp/anim.mov 1 >/private/var/tmp/anim.txt 2>&1 &
        sleep 3
        launchctl asuser $uid /private/var/ngpu/bin/baldur-smooth --all 1 --user $uid >/private/var/tmp/anim-smooth.txt 2>&1
        wait
        report anim.txt 5 "cat /private/var/tmp/anim.txt; tail -5 /private/var/tmp/anim-smooth.txt; ls -la /Users/Shared"
        report anim.mov 60 "cat /private/var/tmp/anim.mov"
        rm -f /private/var/tmp/anim.mov
    fi
    sysctl debug.baldur_film=1
    $as_user notifyutil -p org.baldur.osk.lock-test
    sleep 52
    sysctl debug.baldur_film=0
    report lockscreen.txt 40 "log show --last 90s --info --debug --style compact --predicate 'subsystem == \"org.baldur.osk\" || (process == \"loginwindow\" &&
        eventMessage CONTAINS[c] \"key\")' | tail -60"
}

# How evenly macOS's own animations and a dragged window move, with the graphics driver's two savings off and on (docs/performance.md): the memory of
# thrown-away pictures goes back on another thread (debug.baldur_gpu_free), and WindowServer keeps more of them (org.baldur.pool, in MiB; 0: the default).
animations() {
    desktop_there && console_user || return
    as_user="launchctl asuser $uid sudo -H -u $user"
    smooth="launchctl asuser $uid /private/var/ngpu/bin/baldur-smooth --user $uid"
    [ -c /dev/baldurpace ] || return
    for app in "System Settings" TextEdit Safari; do $as_user open -a "$app"; sleep 6; done
    sleep 15
    report drag-wide.txt 100 "$smooth --drag 2 --wide 1"           # a Safari-sized window, the tablet alone: frosted glass, opaque, opaque without a shadow
    report prof-glass.txt.gz 20 "dmesg | grep -F 'WindowServer:' | gzip -1"        # the plug-in's pass profiler, when nm-prof=1 (stderr-log=1 mirrors WindowServer's stderr into the kernel log)
    report drag-wide-plain.txt 100 "$smooth --drag 2 --wide 1 --plain 1"
    report prof-plain.txt.gz 20 "dmesg | grep -F 'WindowServer:' | gzip -1"
    report drag-wide-bare.txt 100 "$smooth --drag 2 --wide 1 --plain 2"
    # The same two with the processors' boost (both clusters at the top level while pictures keep coming): round 81 found WindowServer's main thread
    # busy 5 ms a picture of the large window on the processor, at the clusters' middle levels.
    report drag-wide-boost.txt 100 "sysctl debug.baldur_cpu_boost=1; $smooth --drag 2 --wide 1; sysctl debug.baldur_cpu_boost=0"
    report drag-wide-plain-boost.txt 100 "sysctl debug.baldur_cpu_boost=1; $smooth --drag 2 --wide 1 --plain 1; sysctl debug.baldur_cpu_boost=0"
    # Where WindowServer's time goes while the Safari-sized window moves: its processor share, and a sample of its threads (round 76 found
    # the plug-in's commit at 0.27 ms and the kernel's cache maintenance at 33 MB/s, neither the 6 ms before the swap).
    report drag-wide-sample.txt.gz 70 "{ $smooth --drag 1 --wide 1 & sleep 1; top -l 3 -s 1 -stats pid,command,cpu,th -n 6 | tail -8; sample WindowServer 3 1 -mayDie -file /dev/stdout 2>&1; wait; } 2>&1 | gzip -1"
    # The same for the opaque window and for the small one: what in WindowServer's own work grows with the window (round 79).
    report drag-plain-sample.txt.gz 70 "{ $smooth --drag 1 --wide 1 --plain 2 & sleep 1; top -l 3 -s 1 -stats pid,command,cpu,th -n 6 | tail -8; sample WindowServer 3 1 -mayDie -file /dev/stdout 2>&1; wait; } 2>&1 | gzip -1"
    report drag-small-sample.txt.gz 70 "{ $smooth --drag 1 & sleep 1; top -l 3 -s 1 -stats pid,command,cpu,th -n 6 | tail -8; sample WindowServer 3 1 -mayDie -file /dev/stdout 2>&1; wait; } 2>&1 | gzip -1"
    # The kernel's own message buffer holds 1 MiB (13 minutes of macOS): saved here, with the boot and the monitor's attach still in it.
    report dmesg.txt.gz 20 "dmesg | gzip -1"
    # WindowServer's Metal plug-in counts the processor time of each of its commits (nmv2-commit-time, patch 0042 of the series).
    report commit-time.txt 40 "log show --last 4m --info --style compact --predicate 'subsystem == \"org.unixnu.nativemetal\"' | grep -a 'nmv2-commit' | tail -8"
    cpu=$(sysctl -n debug.baldur_cpu_load 2>/dev/null); mem=$(sysctl -n debug.baldur_mem 2>/dev/null); boost=$(sysctl -n debug.baldur_cpu_boost 2>/dev/null)
    # name, freeing later, pool, rounds, processor clock policy (0: cores count as busy, the highest clocks), memory clock mode (3: always the highest),
    # boost (1: the highest clocks while a finger or pictures are there)
    for round in "first 1 128 2 ${cpu:-2} ${mem:-2} ${boost:-0}" "boost 1 128 2 ${cpu:-2} ${mem:-2} 1" "clocks 1 128 2 0 3 ${boost:-0}" "again 1 128 1 ${cpu:-2} ${mem:-2} ${boost:-0}"; do
        set -- $round
        sysctl debug.baldur_gpu_free="$2"
        notifyutil -s org.baldur.pool "$3" -p org.baldur.pool
        [ -n "$cpu" ] && sysctl debug.baldur_cpu_load="$5"
        [ -n "$mem" ] && sysctl debug.baldur_mem="$6"
        [ -n "$boost" ] && sysctl debug.baldur_cpu_boost="$7"
        sleep 4
        report "animations-$1.txt" 200 "echo 'freeing later: $2, kept: $3 MiB, processor policy $5, memory mode $6, boost $7'; sysctl debug.baldur_cpu_load debug.baldur_mem debug.baldur_cpu_boost; sysctl -n debug.baldur_gpu_memory; $smooth --all $4
            sysctl -n debug.baldur_gpu_memory; pmset -g therm | tail -3; footprint WindowServer 2>/dev/null | sed -n 1,4p"
    done
    [ -n "$cpu" ] && sysctl debug.baldur_cpu_load="$cpu"
    [ -n "$mem" ] && sysctl debug.baldur_mem="$mem"
    [ -n "$boost" ] && sysctl debug.baldur_cpu_boost="$boost"
    pkill -x Safari
    pkill -x 'System Settings'
    sysctl debug.baldur_gpu_free=1
    sleep 3
    report drag.txt 100 "$smooth --drag 3"
    for hz in 120 60; do            # with baldur-modes=1
        $as_user /private/var/ngpu/bin/baldur-screens --rate "$hz" || continue
        report "drag-$hz.txt" 70 "$as_user /private/var/ngpu/bin/baldur-screens --list | sed -n 1,2p; $smooth --drag 1"
    done
    report screens.txt 20 "$as_user /private/var/ngpu/bin/baldur-screens --rate 165; $as_user /private/var/ngpu/bin/baldur-screens --list"
    pretended=0
    sysctl debug.baldur_dp_pretend=1 >/dev/null 2>&1 && pretended=1  # the same drags with a 4K monitor attached (pretended, or a real one on the cable), and one on the monitor itself
    [ "$lab" -ge 1800 ] && patience=420 || patience=30                # lab 1800: a real monitor may be plugged in by hand within 14 minutes
    for i in $(seq 1 $patience); do [ "$($as_user /private/var/ngpu/bin/baldur-screens --list 2>/dev/null | grep -c '^screen')" -ge 2 ] && break; sleep 2; done
    if [ "$($as_user /private/var/ngpu/bin/baldur-screens --list 2>/dev/null | grep -c '^screen')" -ge 2 ]; then
        sleep 6
        report drag-monitor-small.txt 60 "$as_user /private/var/ngpu/bin/baldur-screens --list | grep '^screen'; $smooth --drag 1"
        report drag-monitor-wide.txt 60 "$smooth --drag 1 --wide 1"
        report drag-on-monitor.txt 40 "$smooth --drag 1 --wide 2"
        if sysctl debug.baldur_dp_copy_threads=1 >/dev/null 2>&1; then    # the same with one thread copying the monitor's picture
            report drag-on-monitor-1thread.txt 40 "sysctl debug.baldur_dp_copy_threads; $smooth --drag 1 --wide 2"
            report drag-monitor-small-1thread.txt 40 "$smooth --drag 1"
            sysctl debug.baldur_dp_copy_threads=4
        fi
        [ "$pretended" -eq 1 ] && sysctl debug.baldur_dp_pretend=0
    fi
    report screens-log.txt 40 "log show --last 4m --info --style compact --predicate 'process == \"WindowServer\" && eventMessage CONTAINS \"Display:\"' | grep -i 'mode\|config\|refresh' | tail -40"
}

# baldur-lab=880: the memory path and nothing else (docs/performance.md, "The memory path"): what the processors reach with the memory's clock not asked
# for, following the work and at the highest, then the Safari-sized window of frosted glass, moved by the program and by a finger. All of it twice.
memory_path() {
    desktop_there && console_user || return
    as_user="launchctl asuser $uid sudo -H -u $user"
    for app in "System Settings" TextEdit Safari; do $as_user open -a "$app"; sleep 6; done      # behind the window, as in the other drag tests
    sleep 15
    for pass in 1 2; do
        memory_modes "memory-$pass.txt"
        sleep 10
        [ -c /dev/baldurpace ] && report "drag-wide-$pass.txt" 100 "launchctl asuser $uid /private/var/ngpu/bin/baldur-smooth --user $uid --drag 2 --wide 1"
        sleep 10
    done
    report dmesg.txt.gz 20 "dmesg | gzip -1"
    for app in "System Settings" TextEdit Safari; do pkill -x "$app"; done
}

# baldur-lab=480: the Safari-sized window of frosted glass, moved by the program and by a finger, and nothing else (docs/performance.md, "The 45 % pass,
# draw by draw"). Twice, because the shaders are compiled during the first. The plug-in's profiler lines are in the kernel's message buffer (stderr-log=1),
# saved after each drag before newer ones push them out. The third report has the plug-in's own counters: which overlap mode and drain it runs with.
glass_pass() {
    desktop_there && console_user || return
    as_user="launchctl asuser $uid sudo -H -u $user"
    [ -c /dev/baldurpace ] || return
    for app in "System Settings" TextEdit Safari; do $as_user open -a "$app"; sleep 6; done      # behind the window, as in the other drag tests
    sleep 15
    for pass in 1 2; do
        report "drag-wide-$pass.txt" 100 "launchctl asuser $uid /private/var/ngpu/bin/baldur-smooth --user $uid --drag 2 --wide 1"
        report "prof-glass-$pass.txt.gz" 20 "dmesg | grep -F 'WindowServer:' | gzip -1"
        report "gpu-clock-$pass.txt" 20 "dmesg | grep -a 'iceland-gpu\] live L\|GpuRecover: \|GpuHang: ' | tail -60 | cut -c1-400"
        sleep 10
    done
    report plug-in.txt 40 "log show --last 6m --info --style compact --predicate 'subsystem == \"org.unixnu.nativemetal\" && process == \"WindowServer\"' | \
        grep -a 'nmv2-fbfetch-drain\|nmv2-force-sysmem\|nmv2-pass-emit\|nmv2-rb-drain\|nmv2-commit' | tail -40 | cut -c1-400"
    report dmesg.txt.gz 20 "dmesg | gzip -1"
    for app in "System Settings" TextEdit Safari; do pkill -x "$app"; done
}

# baldur-lab=610: a window of a program's own dragged by its title bar by the mouse the kernel pretends (baldur-mouse=1; docs/baldur-mouse.md) on the
# pretended monitor (baldur-dp-pretend=60), as fast as a hand does it (ten counts a report), at the times of a real wireless mouse and at even ones; with a
# mouse's movement handed on evenly (debug.baldur_pointer_smooth 8, package/BaldurTouch/BaldurPointer.cpp), as it comes (0), and spread less (5); the two
# take turns, 0 8 8 0, so that what the start does falls on both alike. Then a gaming mouse's 1000 a second, and the panel. The window's place is asked of
# WindowServer every millisecond. The raw records go with each account. Ten minutes, nobody there; three apps behind the window.
mouse_round() {
    desktop_there && console_user || return
    as_user="launchctl asuser $uid sudo -H -u $user"
    for i in $(seq 1 60); do [ -c /dev/baldurmouse ] && break; sleep 2; done      # the drivers start one after another, this one at 34 s; the desktop is there at 7 s (round 228)
    [ -c /dev/baldurmouse ] || { report mouse-first.txt 5 'echo no /dev/baldurmouse: the image needs baldur-mouse=1'; return; }
    drag="launchctl asuser $uid /private/var/ngpu/bin/baldur-mousedrag --user $uid --watch 1"
    caffeinate -d -i -u -t "$((restart + 10))" 3<&- &
    for app in "System Settings" TextEdit Safari; do $as_user open -a "$app"; sleep 6; done      # behind the window, as in the other drag tests
    for i in $(seq 1 60); do [ "$($as_user /private/var/ngpu/bin/baldur-screens --list 2>/dev/null | grep -c '^screen')" -ge 2 ] && break; sleep 2; done   # the pretended monitor comes 60 s after the display driver's start
    sleep 5
    report mouse-screens.txt 20 "$as_user /private/var/ngpu/bin/baldur-screens --list; sysctl debug.baldur_mouse debug.baldur_pointer_smooth"
    n=0
    for what in "0 uneven --screen 2 --uneven 1" "3 uneven --screen 2 --uneven 1" "3 uneven --screen 2 --uneven 1" "0 uneven --screen 2 --uneven 1" "6 uneven --screen 2 --uneven 1" \
                "0 even --screen 2" "3 even --screen 2" "3 even --screen 2" "0 even --screen 2" "0 slow --screen 2 --step16 32 --amplitude 175" "3 slow --screen 2 --step16 32 --amplitude 175" \
                "0 panel --screen 1 --uneven 1 --amplitude 300" "3 panel --screen 1 --uneven 1 --amplitude 300" \
                "3 uneven --screen 2 --uneven 1" "0 uneven --screen 2 --uneven 1" \
                "0 three --screen 2 --step16 48 --amplitude 175" "3 three --screen 2 --step16 48 --amplitude 175" \
                "0 fast --screen 2 --rate 1000 --step16 20" "3 fast --screen 2 --rate 1000 --step16 20" "3 afterfast --screen 2 --uneven 1"; do
        set -- $what
        spread=$1; name=$2; shift 2
        n=$((n + 1))
        sysctl debug.baldur_pointer_smooth="$spread" >/dev/null 2>&1
        sysctl -n debug.baldur_pointer_seen >/dev/null 2>&1
        step="--step16 160 --amplitude 500"
        case "$*" in *step16*amplitude*) step="" ;; *step16*) step="--amplitude 500" ;; *amplitude*) step="--step16 160" ;; esac
        report "mouse-$n-$name-$spread.txt" 60 "sysctl debug.baldur_pointer_smooth; $drag $step $* --raw /tmp/baldur-mouse-raw.txt; sysctl debug.baldur_pointer_seen"
        report "mouse-$n-$name-$spread-raw.txt.gz" 10 "gzip -1c /tmp/baldur-mouse-raw.txt; rm -f /tmp/baldur-mouse-raw.txt"
        sleep 2
    done
    sysctl debug.baldur_pointer_smooth=3 >/dev/null 2>&1
    report mouse-kernel.txt 20 "dmesg | grep -a 'BALDUR Mouse: \|BALDUR Pointer: \|BALDUR HidDevice: \|BALDUR Dp: .*pretend' | tail -80 | cut -c1-300"
    report dmesg.txt.gz 20 "dmesg | gzip -1"
    for app in "System Settings" TextEdit Safari; do pkill -x "$app"; done
}

# baldur-lab=891: one change against how it is, in one start (docs/performance.md, "What the two rounds say"): the clocks' lower floors, debug.baldur_cpu_floors=1, which
# the word baldur-cpu-floors=1 would set. Two starts of the same words differ by an eighth in a resize, so the two take turns inside one: eight minutes of a Safari
# window resized, 0 1 1 0 0 1 1 0, so that what the heat of the minute before does falls on both alike. Every minute begins when a Load line of the kernel has been
# seen (one every 60.1 s): the next one, pair-N-load.txt, has the level of each cluster, how long the fast one stood at its heat limit, and the tablet's power, for one setting
# but for its first second or two. Then drags and openings of the Apps window, 0 1 1 0: what helps one and hurts another is no change to make. frame_drops has made
# all this ready. A report that says NOT SET, NOT PLACED, NOT MEASURED,
# LATE, NO LOAD LINE or "not tried", or has no "page:" lines, does not count, nor does the one it is paired with.
# baldur-lab=2250: the same for half an hour: four blocks of seven minutes without a rest, first the setting the image was started with (none or baldur-cpu-floors=1),
# then the other one twice, then the first again: an image with the word and one without it are each other's mirror. With the battery at 45 C, or no word of it, everything ends.
frame_pairs() {
    look() { dmesg | grep -a 'BALDUR Load: ' | tail -1; }
    kernel_seconds() { echo $(($(date +%s) - $(sysctl -n kern.boottime | sed 's/^{ sec = \([0-9]*\),.*/\1/'))); }
    too_warm() {    # says why when nothing more is to be asked for: the battery at 45 C, or no word of it for two and a half minutes (it comes every 30 to 40 s)
        dmesg | sed -n 's/^\[ *\([0-9]*\)\.[0-9]*\].*iceland-gpu\] live L.* b=\([0-9][0-9]*\)\..*/\1 \2/p' | tail -1 >"$d/battery"
        read -r then warm <"$d/battery" || { echo "nothing is known of the battery"; return 0; }
        [ $(($(kernel_seconds) - then)) -le 150 ] || { echo "the battery's last word is of second $then"; return 0; }
        [ "$warm" -ge 45 ] && echo "the battery has $warm C"
    }
    stopped() {     # before what
        why=$(too_warm) || return 1
        report pair-stopped.txt 5 "echo 'STOPPED before $1: $why'"
    }
    load_line() {   # name: the kernel's next Load line, kept in a report of its own; other lines of the log can run into it
        : >"$d/load"
        line=$(look)
        if [ -n "$line" ] && [ "$line" != "$was" ]; then     # nobody saw it come: the next minute must not begin somewhere behind it
            was=$line
            printf 'LATE, it came while something was still measured: %s\n' "$line" >"$d/load"
        fi
        end=$(($(date +%s) + patience))
        while line=$(look); { [ -z "$line" ] || [ "$line" = "$was" ]; } && [ "$(date +%s)" -lt "$end" ]; do sleep 1; done
        if [ -z "$line" ] || [ "$line" = "$was" ]; then
            echo "NO LOAD LINE in $patience s: what was measured before this has none of its own" >>"$d/load"
            patience=8
        else
            was=$line
            patience=75
            printf '%s\n' "$line" >>"$d/load"
            case $line in "["*"]: BALDUR Load: "*) ;; *) echo "MIXED: the time before that line may be another's" >>"$d/load" ;; esac
        fi
        echo "seen at $(kernel_seconds) s of the kernel's clock" >>"$d/load"
        report "$1" 5 "sed 's/^\(\[[^]]*\]\):.*\(BALDUR Load: \)/\1: \2/; s/^[^[L].*\(BALDUR Load: \)/no time: \1/' $d/load | cut -c1-420"
    }
    floors() {
        sysctl debug.baldur_cpu_floors="$1" >/dev/null 2>&1
        is_set="sysctl debug.baldur_cpu_floors; [ \"\$(sysctl -n debug.baldur_cpu_floors)\" = $1 ] || echo 'NOT SET: $1 was asked for'"
    }
    first=$(sysctl -n debug.baldur_cpu_floors 2>/dev/null)
    turns="0 1 1 0 0 1 1 0"        # each setting comes twice after itself and twice after the other
    openings="0 1 1 0"
    if [ "$restart" -eq 2250 ]; then
        asked=$(echo "$line_words" | sed -n 's/.*baldur-cpu-floors=\([0-9]\).*/\1/p' | head -1)
        report pair-start.txt 5 "echo 'started with floors $first, the boot line asks for ${asked:-0}'; [ '$first' = '${asked:-0}' ] || echo 'NOT SET: this start does not count'"
        [ "$first" = 1 ] && other=0 || { first=0; other=1; }
        block() { echo "$1 $1 $1 $1 $1 $1 $1"; }
        turns="$(block "$first") $(block "$other") $(block "$other") $(block "$first")"
        openings="$first $other $other $first $first $other $other $first"
    fi
    patience=75
    was=$(look)
    load_line pair-0-load.txt
    minute=0
    for floor in $turns; do
        stopped "minute $((minute + 1))" && { openings=; break; }
        minute=$((minute + 1))
        floors "$floor"
        step "pair-$minute-floors-$floor.txt" 56 "date; $is_set; $screens --place com.apple.Safari 60 50 1240 780 || echo 'NOT PLACED'
            $smooth --resize 5 || echo 'NOT MEASURED'; sleep 1; $said"
        [ $((minute % 7)) -eq 0 ] && [ "$restart" -eq 2250 ] && gpu_clock "pairs-to-$minute" 15         # in the time that is waited anyway
        load_line "pair-$minute-load.txt"
    done
    [ -n "$openings" ] && stopped 'the drags' && openings=
    turn=0
    for floor in ${openings:+0 1 1 0}; do        # another size first: the page hears of it and stays for the drag
        turn=$((turn + 1))
        floors "$floor"
        step "pair-drag-$turn-floors-$floor.txt" 45 "$is_set; $screens --place com.apple.Safari 60 50 1200 780; sleep 1
            $screens --place com.apple.Safari 60 50 1240 780 || echo 'NOT PLACED'; $smooth --resize 2 --move 1 || echo 'NOT MEASURED'"
    done
    step dmesg.txt.gz 20 'dmesg | gzip -1'
    stay() {        # so that the page does not go while the openings are measured
        limited 5 /bin/sh -c "$screens --place com.apple.Safari 60 50 $1 780" >/dev/null 2>&1 ||
            report "pair-stay-$1.txt" 5 "echo 'NOT PLACED: the page may go while the openings are measured'"
        left=$(date +%s)
    }
    stay 1200
    turn=0
    for floor in $openings; do
        turn=$((turn + 1))
        floors "$floor"
        step "pair-apps-$turn-floors-$floor.txt" 25 "$is_set; $smooth --apps 1 || echo 'NOT MEASURED'"
        [ "$turn" -eq 4 ] && [ "$restart" -eq 2250 ] && stay 1240
    done
    floors "${first:-0}"
    gpu_clock pairs 30
}

# baldur-lab=720: is a picture right that a program reads back from the GPU (docs/readback.md)? For an image with nm-read=1 on its boot line: the plug-in's waiting is
# turned off and on inside the start by a notification, whose state is kept only as long as somebody holds the name. First baldur-readback and a page of canvases in Safari, off on on
# off; then that page's window is resized, off on on off on off off on. Numbers only. Read by work/drivers/readback/tools/read_readback.py of the lab.
readback_round() {
    desktop_there && console_user || return
    test=/private/var/ngpu/bin/baldur-readback
    [ -x "$test" ] || { report readback-1-off.txt 5 'echo NOT MEASURED: no baldur-readback'; return; }
    as_user="launchctl asuser $uid sudo -H -u $user"
    smooth="launchctl asuser $uid /private/var/ngpu/bin/baldur-smooth --user $uid"
    screens="$as_user /private/var/ngpu/bin/baldur-screens"
    caffeinate -d -i -t "$((restart + 10))" 3<&- &
    d=/Users/Shared/baldur-canvas
    rm -rf "$d"
    mkdir -p "$d"
    chmod 777 "$d"
    cat >"$d/page.html" <<'PAGE'
<!doctype html><meta charset=utf-8><title>Y700 canvas</title>
<style>
body { margin: 0; font: 16px/1.5 -apple-system, sans-serif; color: #222; background: #f6f6f8 }
main { display: grid; grid-template-columns: repeat(auto-fill, minmax(190px, 1fr)); gap: 16px; padding: 24px }
main div { background: #fff; border-radius: 12px; box-shadow: 0 2px 8px #0002; overflow: hidden }
main p { margin: 8px 12px }
main canvas { width: 100%; display: block; aspect-ratio: 8/5 }
</style>
<body><main></main>
<script>
// Paints canvases, reads each back at once and again half a second later, in the ways that pages use, and counts the pixels that differ or are black (no picture has a
// dark one). Then how often a large canvas is painted a second. Numbers only.
const name = 'BLOCK', said = [], pause = t => new Promise(f => setTimeout(f, t));
let told = 0;
const tell = async t => {                   // numbered, and again if nobody listened just then
  const url = 'http://127.0.0.1:8099/t?' + encodeURIComponent(`${name}: #${++told} ${t}`);
  for (let i = 0; i < 20; ++i) try { return await fetch(url, {mode: 'no-cors', cache: 'no-store'}) } catch { await pause(200) }
};
const mark = (x, w, h, i) => { x.fillStyle = `rgb(${40 + i * 15} 200 90)`, x.fillRect(w - 32, h - 32, 32, 32) };      // a known colour, drawn last: is a late reading this very picture?
const paint = (x, w, h, i) => {
  const g = x.createLinearGradient(0, 0, w, h);
  g.addColorStop(0, `hsl(${i * 30} 70% 60%)`), g.addColorStop(1, `hsl(${i * 30 + 80} 70% 40%)`);
  x.fillStyle = g, x.fillRect(0, 0, w, h), x.fillStyle = '#fff6';
  for (let k = 0; k < 40; ++k) x.beginPath(), x.arc((k * 97 + i * 31) % w, (k * 61) % h, 8 + k % 30, 0, 7), x.fill();
  mark(x, w, h, i);
};
const canvas = (w, h, how) => { const c = document.createElement('canvas'); c.width = w, c.height = h; return [c, c.getContext('2d', how)] };
const pixels = async (url, w, h) => {       // on a canvas of the processor's own
  const i = new Image();
  i.src = url;
  await i.decode();
  const [, x] = canvas(w, h, {willReadFrequently: true});
  x.drawImage(i, 0, 0);
  return x.getImageData(0, 0, w, h).data;
};
const ways = {
  png: c => c.toDataURL('image/png'),
  jpeg: c => c.toDataURL('image/jpeg', 0.8),
  blob: c => new Promise(f => c.toBlob(b => f(URL.createObjectURL(b)), 'image/png')),
  data: (c, x) => x.getImageData(0, 0, c.width, c.height).data,
};
const main = document.querySelector('main');
const run = async () => {
  await pause(1500);
  for (const [w, h, many] of [[640, 400, 12], [1600, 1000, 4]]) for (const way in ways) {
    const all = [];
    let took = 0;
    for (let i = 0; i < many; ++i) {
      const [c, x] = canvas(w, h);
      paint(x, w, h, i);
      const from = performance.now(), early = ways[way](c, x);
      took += performance.now() - from;
      all.push([c, x, early]);
      if (way === 'jpeg' && w === 640) main.insertAdjacentHTML('beforeend', `<div><p><b>Card ${i + 1}</b></p><p>The quick brown fox jumps over the lazy dog, and nobody minds. 天地玄黄，宇宙洪荒。</p></div>`), main.lastChild.prepend(c);
    }
    await pause(500);
    let wrong = 0, most = 0, last = -1, stays = 0;
    for (const [i, [c, x, early]] of all.entries()) {
      const get = async v => way === 'data' ? v : pixels(await v, w, h);
      const a = await get(early);
      mark(x, w, h, i);                     // so that nothing kept from the first reading is taken
      x.getImageData(0, 0, 1, 1);
      await pause(50);
      const b = await get(ways[way](c, x)), at = ((h - 16) * w + w - 16) * 4;
      let n = 0, row = -1, dark = Math.abs(b[at] - 40 - i * 15) > 8 || Math.abs(b[at + 1] - 200) > 8 || Math.abs(b[at + 2] - 90) > 8 ? 1 : 0;
      for (let p = 0; p < a.length; p += 4) {
        if (b[p] < 24 && b[p + 1] < 24 && b[p + 2] < 24) ++dark;
        if (a[p] !== b[p] || a[p + 1] !== b[p + 1] || a[p + 2] !== b[p + 2] || a[p] < 24 && a[p + 1] < 24 && a[p + 2] < 24) ++n, row = p / 4 / w | 0;
      }
      if (n) ++wrong;
      if (dark) ++stays;
      if (n > most) most = n, last = row;
    }
    said.push(`${way} ${w}x${h}: canvases ${many}, wrong ${wrong}, stays ${stays}, most ${most} of ${w * h} pixels, down to row ${last}, ${(took / many).toFixed(2)} ms each`);
  }
  const [c, x] = canvas(1600, 1000);
  c.style.cssText = 'position: fixed; right: 0; bottom: 0; width: 400px';
  document.body.append(c);
  let n = 0, first = 0, before = 0, most = 0;
  await new Promise(done => {
    const f = t => {
      if (!n) first = t; else most = Math.max(most, t - before);
      before = t;
      if (t - first >= 4000) return done();
      paint(x, 1600, 1000, n++ % 12);
      requestAnimationFrame(f);
    };
    requestAnimationFrame(f);
  });
  c.remove();
  said.push(`painted ${n} times in ${Math.round(before - first)} ms, longest gap ${Math.round(most)} ms`);
  for (let i = 0; i < said.length; ++i) await tell(`${i + 1} of ${said.length}: ${said[i]}`), await pause(100);
  document.title = 'done';
};
run().catch(e => tell(`NOT MEASURED: ${e}`));
let m = 0, first = 0, last = 0, most = 0, timer;
addEventListener('resize', () => {
  const t = performance.now();
  if (m++) most = Math.max(most, t - last); else first = t, most = 0;
  last = t;
  clearTimeout(timer), timer = setTimeout(() => {
    if (m > 2) tell(`${m} sizes in ${Math.round(last - first)} ms, ${(1000 * (m - 1) / (last - first)).toFixed(1)} a second, longest gap ${Math.round(most)} ms`);
    m = 0;
  }, 500);
});
</script>
PAGE
    : >"$d/told.txt"
    : >"$d/listening"
    while [ -e "$d/listening" ]; do printf 'HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n' | nc -l 127.0.0.1 8099 >>"$d/told.txt" || sleep 0.2; done 3<&- &
    said="sed -n 's/^GET .t.\\([^ ]*\\) .*/    \\1/p' $d/told.txt | sed 's/%20/ /g; s/%2C/,/g; s/%3A/:/g; s/%23/#/g'; : >$d/told.txt"
    notifyutil -w org.baldur.readwait >/dev/null 2>&1 3<&- &
    holder=$!
    sleep 1
    turn() {        # off or on
        [ "$1" = off ] && state=2 || state=1
        notifyutil -s org.baldur.readwait "$state" -p org.baldur.readwait
        sleep 1
        is_set="[ \"\$(notifyutil -g org.baldur.readwait)\" = 'org.baldur.readwait $state' ] && echo 'switch $1' || echo 'NOT SET: $1 was asked for'"
    }
    now=$(date +%s)
    part=0
    for way in off on on off; do
        part=$((part + 1))
        turn "$way"
        # Into a file first, and told when the kernel's early log is through: of two reports at once the later ends the other (rounds 205 and 214 lost half of part 1 that way).
        limited 75 /bin/sh -c "date; $is_set; $as_user $test || echo 'NOT MEASURED'" >"$d/readback-$part.txt" 2>&1 || echo 'NOT MEASURED: ended by the clock' >>"$d/readback-$part.txt"
        n=0
        until [ -e "$early_told" ] || [ "$n" -ge 60 ]; do sleep 1; n=$((n + 1)); done
        step "readback-$part-$way.txt" 10 "cat $d/readback-$part.txt"
        # A folder of this start's own: Safari opens the last start's tab again before the page is there, and then refuses the same name for good (rounds 222, 223).
        mkdir -p "$d/$now" && chmod 755 "$d/$now"
        sed "s/BLOCK/part $part/" "$d/page.html" >"$d/$now/page-$part.html"
        chmod 644 "$d/$now/page-$part.html"
        $as_user open -a Safari "$d/$now/page-$part.html"
        step "canvas-$part-$way.txt" 65 "$is_set; n=0
            until grep -q 'part%20$part%3A%20%23[0-9]*%20\\(9%20of%209\\|NOT\\)' $d/told.txt || [ \$n -ge 55 ]; do sleep 1; n=\$((n + 1)); done
            sleep 1; $said"
    done
    part=0
    for way in off on on off on off off on; do
        part=$((part + 1))
        turn "$way"
        step "resize-$part-$way.txt" 45 "$is_set; $screens --place com.apple.Safari 60 50 1240 780 || echo 'NOT PLACED'; $smooth --resize 2 || echo 'NOT MEASURED'; sleep 1; $said"
    done
    turn off        # the plug-in says its counts when the switch turns, at the next call that asks for it
    limited 10 /bin/sh -c "$screens --place com.apple.Safari 60 50 1200 780" >/dev/null 2>&1
    sleep 2
    step plug-in.txt 45 "log show --last 14m --info --style compact --predicate 'subsystem == \"org.unixnu.nativemetal\" && eventMessage BEGINSWITH \"nmv2-read-wait\"' | cut -c1-260 | tail -400"
    step dmesg.txt.gz 20 'dmesg | gzip -1'
    pkill -x Safari
    rm -f "$d/listening"
    pkill -f 'nc -l 127.0.0.1 8099'
    kill "$holder"
    rm -rf "$d"
}

# baldur-lab=890: the owner's two reports of 28 December (docs/performance.md, "A window that is resized, and the first Apps window"): the Apps window, whose
# first opening drops pictures, and a Safari window that is made larger and smaller. First the Apps window, because only its first opening after the start is
# a cold one; then again with the program that draws it started anew, so that what is cold in that program is told from what is cold elsewhere. Then
# Safari with a page of its own, that page empty, and three windows of baldur-smooth: what is WebKit's, the page's, the program's and macOS's own part.
frame_drops() {
    desktop_there && console_user || return
    [ -c /dev/baldurpace ] || { report apps-first.txt 5 'echo no /dev/baldurpace: the image needs baldur-pace=1'; return; }
    as_user="launchctl asuser $uid sudo -H -u $user"
    smooth="launchctl asuser $uid /private/var/ngpu/bin/baldur-smooth --user $uid"
    screens="$as_user /private/var/ngpu/bin/baldur-screens"
    caffeinate -d -i -t "$((restart + 10))" 3<&- &
    d=/Users/Shared/baldur-frames
    rm -rf "$d"
    mkdir -p "$d"
    chmod 777 "$d"
    cpu=$(sysctl -n debug.baldur_cpu_load 2>/dev/null); mem=$(sysctl -n debug.baldur_mem 2>/dev/null); boost=$(sysctl -n debug.baldur_cpu_boost 2>/dev/null)
    clocks() {      # processor policy, memory mode, boost: as in animations; nothing: as they were
        [ -n "$cpu" ] && sysctl debug.baldur_cpu_load="${1:-$cpu}"
        [ -n "$mem" ] && sysctl debug.baldur_mem="${2:-$mem}"
        [ -n "$boost" ] && sysctl debug.baldur_cpu_boost="${3:-$boost}"
    } >/dev/null 2>&1
    gpu_clock() {   # name, how many: the governor's lines of every 30 s: the clock and the load then, and the average since the line before
        report "gpu-clock-$1.txt" 10 "date; sysctl debug.baldur_cpu_load debug.baldur_mem debug.baldur_cpu_boost; dmesg | grep -a 'iceland-gpu\] live L\|GpuRecover: \|GpuHang: ' |
            sed 's/^\(\[[^]]*\]\):.*\(\[iceland-gpu\] live L\)/\1 \2/' | tail -${2:-5} | cut -c1-300"
    }
    plug_in() {     # name, for how long back: commits and shaders of every program that draws
        report "$1" 45 "log show --last $2 --info --style compact --predicate 'subsystem == \"org.unixnu.nativemetal\"' |
            grep -a 'nmv2-commit-time\|nmv2-shaders\|nmv2-air-cache' | tail -400 | cut -c1-330"
    }

    step apps-first.txt 40 "date; sysctl debug.baldur_cpu_floors; $smooth --apps 3 | tee $d/apps.txt"
    gpu_clock apps-first
    sleep 9         # the plug-in's count of shaders comes ten seconds after the last compile
    plug_in apps-plug-in.txt 3m
    hosts=; others=
    for pid in $(sed -n 's/^    came: .* (pid \([0-9]*\)).*/\1/p' "$d/apps.txt" | sort -u); do
        name=$(ps -p "$pid" -o comm= 2>/dev/null)
        case ${name##*/} in
        Dock|Spotlight|Launchpad|Apps) hosts="$hosts ${name##*/}" ;;        # launchd starts these again by itself
        *) others="$others $(printf %s "${name##*/}" | tr -d "'")" ;;
        esac
    done
    if [ -n "$hosts" ]; then
        anew() { for name in $hosts; do pkill -x "$name"; done; sleep 10; }
        anew
        step apps-anew.txt 35 "echo 'started anew:$hosts'; $smooth --apps 2"
        gpu_clock apps-anew
        anew
        clocks 0 3 1
        step apps-anew-clocks.txt 35 "echo 'started anew:$hosts, the highest clocks'; $smooth --apps 2"
        clocks
        anew
        step apps-anew-samples.txt.gz 45 "{ for p in $hosts WindowServer iconservicesagent; do (sleep 1; sample \$p 4 1 -mayDie -file $d/s-\$p.txt >/dev/null 2>&1) & done
            $smooth --apps 1; wait; cat $d/s-*.txt; rm -f $d/s-*.txt; } 2>&1 | gzip -1"
    else
        report apps-anew.txt 5 "echo 'the Apps window belongs to: ${others:-nobody}; nothing was started anew'"
    fi

    cat >"$d/page.html" <<'PAGE'
<!doctype html><meta charset=utf-8><title>Y700</title>
<style>
body { margin: 0; font: 16px/1.5 -apple-system, sans-serif; color: #222; background: #f6f6f8 }
header { position: sticky; top: 0; padding: 12px 24px; background: #fffc; -webkit-backdrop-filter: blur(20px); backdrop-filter: blur(20px); border-bottom: 1px solid #ddd; z-index: 1 }
header span { margin-right: 20px }
main { display: grid; grid-template-columns: minmax(0, 3fr) minmax(170px, 1fr); gap: 24px; padding: 24px }
article { columns: 2 240px }
section { display: grid; grid-template-columns: repeat(auto-fill, minmax(190px, 1fr)); gap: 16px; padding: 0 24px 24px }
section div { background: #fff; border-radius: 12px; box-shadow: 0 2px 8px #0002; overflow: hidden }
section p { margin: 8px 12px }
img { width: 100%; display: block; aspect-ratio: 8/5; object-fit: cover }
</style>
<body>
<script>
const full = true;
const tell = t => { new Image().src = 'http://127.0.0.1:8099/t?' + encodeURIComponent((full ? 'page: ' : 'empty page: ') + t) };
if (full) {
  const line = 'The quick brown fox jumps over the lazy dog, and nobody minds. 天地玄黄，宇宙洪荒。日月盈昃，辰宿列张。 ';
  const pictures = [...Array(12).keys()].map(i => {
    const c = document.createElement('canvas'), x = c.getContext('2d');
    c.width = 640, c.height = 400;
    const g = x.createLinearGradient(0, 0, 640, 400);
    g.addColorStop(0, `hsl(${i * 30} 70% 60%)`), g.addColorStop(1, `hsl(${i * 30 + 80} 70% 40%)`);
    x.fillStyle = g, x.fillRect(0, 0, 640, 400), x.fillStyle = '#fff6';
    for (let k = 0; k < 40; ++k) x.beginPath(), x.arc((k * 97 + i * 31) % 640, (k * 61) % 400, 8 + k % 30, 0, 7), x.fill();
    return c.toDataURL('image/jpeg', 0.8);
  });
  const some = (n, f) => [...Array(n).keys()].map(f).join('');
  const cards = (from, n) => some(n, i => `<div><img src="${pictures[(from + i) % 12]}"><p><b>Card ${from + i + 1}</b></p><p>${line}</p></div>`);
  document.body.insertAdjacentHTML('afterbegin', `<header>${some(8, i => `<span>Menu ${i + 1}</span>`)}</header>
    <section>${cards(0, 8)}</section>
    <main><article>${some(24, i => `<p>${line.repeat(2 + i % 4)}</p>`)}</article><aside>${some(20, i => `<p><b>${i + 1}</b> ${line}</p>`)}</aside></main>
    <section>${cards(8, 64)}</section>`);
  scrollTo(0, 90);      // something for the header to blur
}
// The page's own view of it: how many new sizes a second it is told, from the first to the last of a movement. Whether it also drew each is not known here.
// The layout for a size is done before; what one costs is measured once, at rest.
let n = 0, first = 0, last = 0, most = 0, timer, idle;
const leave = () => { clearTimeout(idle); idle = setTimeout(() => location.replace('about:blank'), 150000) };      // no missing file in Safari's next start
const done = () => {
  if (n < 3) tell(`only ${n} new sizes, now ${innerWidth}x${innerHeight}`);
  else tell(`${n} sizes in ${Math.round(last - first)} ms, ${(1000 * (n - 1) / (last - first)).toFixed(1)} a second, longest gap ${Math.round(most)} ms, now ${innerWidth}x${innerHeight}`);
  n = 0; leave();
};
addEventListener('resize', () => {
  const t = performance.now();
  if (n++) most = Math.max(most, t - last); else first = t, most = 0;
  last = t;
  clearTimeout(timer), timer = setTimeout(done, 500);
});
setTimeout(() => {
  let k = -1, from = 0;
  const f = t => {
    if (++k === 0) from = t;
    if (t - from < 1000) return requestAnimationFrame(f);
    const wide = innerWidth, began = performance.now();
    for (let i = 1; i <= 40; ++i) document.body.style.width = `${wide - 7 * i}px`, void document.body.offsetHeight;
    const took = (performance.now() - began) / 40;
    document.body.style.width = '';
    tell(`at rest it may draw ${(1000 * k / (t - from)).toFixed(1)} times a second, one layout takes ${took.toFixed(2)} ms`);
  };
  requestAnimationFrame(f);
}, 3000);
leave();
</script>
PAGE
    sed 's/^const full = true;/const full = false;/' "$d/page.html" >"$d/empty.html"
    chmod 644 "$d/page.html" "$d/empty.html"
    : >"$d/told.txt"
    : >"$d/listening"
    while [ -e "$d/listening" ]; do printf 'HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n' | nc -l 127.0.0.1 8099 >>"$d/told.txt" || sleep 1; done 3<&- &
    said="sed -n 's/^GET .t.\\([^ ]*\\) .*/    \\1/p' $d/told.txt | sed 's/%20/ /g; s/%2C/,/g; s/%3A/:/g'; : >$d/told.txt"
    resized() {     # name, rounds, what baldur-smooth is told besides
        case $3 in
        *--whose*) step "$1.txt" 60 "date; $smooth --resize $2 $3" ;;
        *) step "$1.txt" 60 "date; $screens --place com.apple.Safari 60 50 1240 780 || echo 'NOT PLACED'; $smooth --resize $2 $3 || echo 'NOT MEASURED'; sleep 1; $said" ;;
        esac
        gpu_clock "$1"
    }
    frames_end() {      # seconds after $left in which the page goes by itself
        while [ $(($(date +%s) - left)) -lt "$1" ]; do sleep 2; done
        pkill -x Safari
        rm -f "$d/listening"
        pkill -f 'nc -l 127.0.0.1 8099'
        rm -rf "$d"
    }
    [ "$restart" -ne 890 ] && sed -i '' 's/150000);/90000);/' "$d/page.html"      # the round's end comes sooner after the last new size; no wait in it is as long
    $as_user open -a Safari "$d/page.html"
    sleep 14
    if [ "$restart" -ne 890 ]; then
        frame_pairs
        frames_end 95
        return
    fi
    resized resize-safari 3
    resized move-safari 2 "--move 1"
    clocks "$cpu" "$mem" 1
    resized resize-safari-boost 2
    clocks 0 3 1
    resized resize-safari-clocks 2
    clocks
    resized resize-safari-again 2
    # Who does what meanwhile: inside the second round, once the first has said its numbers. The page's process is the one that works most just then.
    step resize-safari-samples.txt.gz 70 "{ $smooth --resize 1 >$d/s-round.txt & n=0
        until grep -q '^resized 0' $d/s-round.txt || [ \$n -ge 100 ]; do sleep 0.2; n=\$((n + 1)); done
        sleep 1.6; web=\$(ps -axo pid=,%cpu=,comm= | grep '/com.apple.WebKit.WebContent' | sort -k 2 -n -r | awk 'NR == 1 {print \$1}')
        for p in WindowServer Safari \$web; do sample \$p 3 1 -mayDie -file $d/s-\$p.txt >/dev/null & done
        wait; cat $d/s-*.txt; rm -f $d/s-*.txt; : >$d/told.txt; } 2>&1 | gzip -1"
    $as_user open -a Safari "$d/empty.html"
    sleep 7
    resized resize-safari-empty 2
    # WebKit draws a page about 60 times a second and no more ("Prefer Page Rendering Updates near 60fps" among Safari's feature flags): on a screen of 165 Hz every
    # third refresh, 55. Safari is started twice in the same way, with the rule and without it, by the name under which Safari keeps that choice, for that start
    # only. The page says at rest how often it may draw: about 55 and then more than 100, or the word did not work.
    # With nm-keep=1 the plug-in writes down what it imports, once it is quiet: a program that is ended before that takes it along, and what is given back near a movement's end
    # may be found again 5 s later.
    keeps=$(echo "$line_words" | grep -Eo '(^|[ "<])nm-keep=1([ ">]|$)' | head -1)
    for rule in "sixty YES" "every NO"; do
        [ -z "$keeps" ] || sleep 9
        pkill -x Safari
        n=0
        while pgrep -x Safari >/dev/null && [ "$n" -lt 15 ]; do sleep 1; n=$((n + 1)); done        # one that still runs would not read the word
        if pgrep -x Safari >/dev/null; then report "resize-safari-${rule% *}.txt" 5 "echo NOT MEASURED: Safari did not end"; continue; fi
        sleep 2
        $as_user open -a Safari "$d/page.html" --args -WebKitExperimentalPreferPageRenderingUpdatesNear60FPSEnabled "${rule#* }"
        sleep 14
        resized "resize-safari-${rule% *}" 2
    done
    left=$(date +%s)
    resized resize-own 2 "--whose 2"
    resized resize-text 2 "--whose 3"
    resized resize-glass 2 "--whose 4"
    clocks 0 3 1
    resized resize-text-clocks 2 "--whose 3"
    clocks
    plug_in plug-in.txt 14m
    [ -z "$keeps" ] || step keep.txt.gz 100 "log show --last 14m --style compact --predicate 'subsystem == \"org.unixnu.nativemetal\" && eventMessage BEGINSWITH \"nmv2-keep\"' | gzip -1"
    step apps-late.txt 30 "$smooth --apps 2"
    step dmesg.txt.gz 20 "dmesg | gzip -1"
    frames_end 155
}

# baldur-lab=690: the first Apps window after the login (docs/performance.md, "Next: what the first Apps window waits for"), and what is done in it: by the kernel's
# counters every 2 ms (baldur-watch), by stacks every 10 ms (spindump), and by a small film of the panel, which says whether a gap can be seen at all. Then once more as it is,
# and six times with the program that draws it started anew: with everything, without the stacks, with nothing, and back, which shows what the looking itself costs.
# Everything is measured into files and told afterwards: whoever opens the lab's device ends the report that is being written, and the kernel's early log comes just then.
apps_look() {
    desktop_there && console_user || return
    [ -c /dev/baldurpace ] || { report look-first.txt 5 'echo no /dev/baldurpace: the image needs baldur-pace=1'; return; }
    bin=/private/var/ngpu/bin
    smooth="launchctl asuser $uid $bin/baldur-smooth --user $uid"
    hers="Siri AI"                          # launchd: com.apple.campo
    around="WindowServer Dock iconservicesagent lsd cfprefsd siriactionsd"
    caffeinate -d -i -t "$((restart + 10))" 3<&- &
    d=/private/var/tmp/baldur-look
    rm -rf "$d"
    mkdir -p "$d"
    chmod 700 "$d"
    opening() {     # name; looked at with: 2 counters, film and stacks, 1 counters and film, 0 nothing
        rm -f "$d"/watch.txt "$d"/stacks.* "$d/film"
        [ "$2" -ge 1 ] && { sysctl debug.baldur_film=1 >/dev/null 2>&1 || echo 'the film was not kept: it did not begin' >"$d/film"; }
        began=$(date '+%F %T')
        limited 90 /bin/sh -c "
            [ $2 -ge 1 ] && { $bin/baldur-watch 9 '$hers' $around >$d/watch.txt 2>&1 & }
            [ $2 -eq 2 ] && { { spindump '$hers' 8 10 -onlyTarget $(for p in $around; do printf -- '-proc %s ' "$p"; done) -noProcessingWhileSampling -timeline -timelimit 60 -o $d/stacks.txt >$d/stacks.log 2>&1; echo \"spindump ended with \$?\" >>$d/stacks.log; } & }
            sleep 1
            $smooth --apps 1 --times 1 || echo 'NOT MEASURED'
            wait" >"$d/look.txt" 2>&1
        ended=$(date '+%F %T')
        if [ "$2" -ge 1 ]; then             # not while a report is open
            tries=0
            until sysctl debug.baldur_film=0 >/dev/null 2>&1; do
                tries=$((tries + 1))
                [ "$tries" -ge 5 ] && { echo 'the film was not kept' >"$d/film"; break; }
                sleep 2
            done
        fi
        report "look-$1.txt" 10 "echo 'from $began to $ended, looked at with $2'; cat $d/anew 2>/dev/null; cat $d/look.txt; cat $d/film $d/watch.txt 2>/dev/null; tail -5 $d/stacks.log 2>/dev/null; ls -l $d/stacks.txt 2>/dev/null"
        [ "$2" -eq 2 ] || return 0
        report "look-$1-stacks.txt.gz" 30 "gzip -1 <$d/stacks.txt"
        echo "$1,$began,$ended" >>"$d/windows"
    }
    anew() {        # the program that draws the window, ended and there again; killed, because launchd leaves it alone when it ends well
        was=$(pgrep -x "$hers")
        pkill -9 -x "$hers"
        sleep 8
        pgrep -qx "$hers" || launchctl kickstart "gui/$uid/com.apple.campo" >/dev/null 2>&1
        sleep 8
        is=$(pgrep -x "$hers" | tr '\n' ' ')
        if [ "$(echo "$is" | wc -w)" -eq 1 ] && ! echo "$was" | grep -qx "${is% }"; then echo "started anew: $was, now $is"; else echo "NOT ANEW: $was, now $is"; fi >"$d/anew"
    }
    opening first 2
    opening again 2
    turn=0
    for how in 2 1 0 0 1 2; do
        turn=$((turn + 1))
        up=$(($(date +%s) - $(sysctl -n kern.boottime | sed 's/^{ sec = \([0-9]*\),.*/\1/')))
        [ $((up + 160)) -gt $((restart - 40)) ] && { report "look-anew-$turn.txt" 5 "echo not tried: no time left"; continue; }      # 16 s, 90 at most, and the reports
        anew
        opening "anew-$turn" "$how"
    done
    # What the programs said themselves in those that were looked at with everything.
    while IFS=, read -r name from to; do
        step "look-$name-log.txt.gz" 40 "log show --start '$from' --end '$to' --info --debug --style compact --predicate 'process == \"$hers\" || process == \"WindowServer\" ||
            process == \"Dock\" || process == \"iconservicesagent\" || process == \"siriactionsd\"' | tail -c 6000000 | gzip -1"
    done <"$d/windows"
    step dmesg.txt.gz 20 'dmesg | gzip -1'
    rm -rf "$d"
}

queue_ms() { sysctl -n debug.baldur_queue 2>/dev/null; }      # the clock by which the lines of baldur-queue=1 say when a job was given

# baldur-lab=390: who is ahead of the desktop on the GPU when a picture comes late (docs/desktop-queue.md)? For an image with baldur-queue=1 on its boot line, whose lines in the
# kernel's log say it. The owner's steps of 29 December: the first Apps window after the login, Safari for the first time, its first full screen; then Safari ended and started
# again, twice. Told afterwards from files, because the kernel's early log comes at 30 s and would end a report. Read by work/drivers/queue/tools/read_queue.py of the lab.
desktop_queue() {
    desktop_there && console_user || return
    [ -c /dev/baldurpace ] && queue_ms >/dev/null || { report queue-apps.txt 5 'echo NOT MEASURED: the image needs baldur-pace=1 and baldur-queue=1'; return; }
    as_user="launchctl asuser $uid sudo -H -u $user"
    smooth="launchctl asuser $uid /private/var/ngpu/bin/baldur-smooth --user $uid"
    screens="$as_user /private/var/ngpu/bin/baldur-screens"
    caffeinate -d -i -t "$((restart + 10))" 3<&- &
    d=/Users/Shared/baldur-queue
    rm -rf "$d"
    mkdir -p "$d"
    chmod 777 "$d"
    {
        echo '<!doctype html><meta charset=utf-8><title>Y700</title><style>body { font: 17px/1.6 -apple-system; margin: 40px; columns: 3 } p { border-radius: 12px; padding: 12px;'
        echo 'background: linear-gradient(120deg, #cde, #fed); box-shadow: 0 2px 10px #0003 }</style>'
        i=0
        while [ $i -lt 120 ]; do i=$((i + 1)); echo "<p>$i The quick brown fox jumps over the lazy dog. 天地玄黄，宇宙洪荒。日月盈昃，辰宿列张。"; done
    } >"$d/page.html"
    chmod 644 "$d/page.html"
    said="grep -aoE 'BALDUR (Queue|Turn): .*|BALDUR Dp: .*waited for the GPU.*|BALDUR Gpu(Hang|Recover): .*|\[iceland-gpu\] live L.*' | cut -c1-600; echo that was all"
    from=$(queue_ms)
    limited 40 /bin/sh -c "date; $smooth --apps 2 || echo 'NOT MEASURED'; echo ended" >"$d/apps.txt" 2>&1
    echo "from $from to $(queue_ms) ms" >>"$d/apps.txt"
    sleep 12                                    # the kernel adds up every ten seconds
    dmesg >"$d/kernel.txt" || echo 'NOT READ' >>"$d/apps.txt"
    step queue-apps.txt 15 "cat $d/apps.txt; cat $d/kernel.txt | $said"
    for turn in 1 2 3; do
        pgrep -qx Safari && { report "queue-safari-$turn.txt" 5 'echo NOT A START: Safari is there already'; break; }
        from=$(queue_ms)
        limited 60 /bin/sh -c "date; $smooth --watch 9 & watch=\$!; sleep 1; $as_user open -a Safari $d/page.html || echo 'NOT OPENED'; wait \$watch || echo 'NOT WATCHED'
            $screens --place com.apple.Safari 60 50 1240 780 || echo 'NOT PLACED'; sleep 1; $smooth --safari 1 || echo 'NOT MEASURED'; echo ended" >"$d/safari.txt" 2>&1
        echo "from $from to $(queue_ms) ms" >>"$d/safari.txt"
        sleep 12
        dmesg >"$d/kernel.txt" || echo 'NOT READ' >>"$d/safari.txt"
        step "queue-safari-$turn.txt" 15 "cat $d/safari.txt; cat $d/kernel.txt | $said"
        pkill -U "$uid" -x Safari
        for wait in 1 2 3 4 5 6 7 8 9 10; do pgrep -qx Safari || break; sleep 1; done
        sleep 4
    done
    slow_jobs step
    step dmesg.txt.gz 20 'dmesg | gzip -1'
    rm -rf "$d"
}

# baldur-lab=500: what the kernel's own work costs, for the image with the kernel's checks off (validation_disables=, docs/performance.md, "The kernel's
# checks") and its control: forks, program starts, system calls, a pipe between two programs, fresh memory. Seven passes, all with macOS's own tools; the last
# report has each line's median. The first says which checks are off, so that a word that never reached the kernel is seen at once.
kernel_costs() {
    desktop_there || return
    sleep 60                                    # the programs that start with the desktop
    costs=/private/var/tmp/baldur-costs.txt
    rm -f "$costs"
    report kernel-checks.txt 10 'sysctl kern.kern_feature_overrides vm.madvise_free_debug_sometimes kern.bootargs hw.pagesize vm.loadavg'
    for pass in 1 2 3 4 5 6 7; do
        report "kernel-costs-$pass.txt" 50 '
            each() {    # a loop that did not run to its end has no time
                if took=$(/usr/bin/time -p /bin/dash -e -c "$2" 2>&1 >/dev/null); then echo "$1: $(echo "$took" | grep "^real\|^user\|^sys" | tr "\n" " ")"
                else echo "$1: FAILED: $(echo "$took" | head -1)"; fi
            }
            sysctl vm.loadavg
            {
                each "1000 forks" "i=0; while [ \$i -lt 1000 ]; do ( : ); i=\$((i+1)); done"
                each "400 program starts" "i=0; while [ \$i -lt 400 ]; do /usr/bin/true; i=\$((i+1)); done"
                each "1000000 system calls" "/bin/dd if=/dev/zero of=/dev/null bs=1 count=500000 2>/dev/null"
                each "200000 bytes through a pipe, one by one" "[ \$(/bin/dd if=/dev/zero bs=1 count=200000 2>/dev/null | /bin/dd bs=1 2>/dev/null | wc -c) -eq 200000 ]"
                each "8 times 256 MB of fresh memory" "for i in 1 2 3 4 5 6 7 8; do /bin/dd if=/dev/zero of=/dev/null bs=256m count=1 2>/dev/null; done"
            } | tee -a '"$costs"
        sleep 3
    done
    report kernel-medians.txt 10 'sed "s/: .*//" '"$costs"' | sort -u | while read -r what; do
        for figure in real sys; do
            grep -F "$what: real " '"$costs"' | sed "s/.* $figure //; s/ .*//" | sort -n |
                awk -v what="$what, $figure" "{ v[NR] = \$1 } END { if (NR) printf \"%s: %.2f s, the median of %d passes\\n\", what, (v[int((NR + 1) / 2)] + v[int(NR / 2) + 1]) / 2, NR }"
        done
    done'
    report kernel-load.txt 20 "dmesg | grep -a 'BALDUR Load' | tail -20 | cut -c1-600"
    rm -f "$costs"
}

# baldur-lab=1750: the idle desktop's power, 300 s each: as it is, lower clock floors, hardly any, lower floors at 60 Hz, as it is at 60 Hz. The
# kernel's Load and Idle lines (every 60 s) carry the battery's power; with baldur-cpuidle-ab=150 the retention state changes inside each stretch.
heat() {
    desktop_there && console_user || return
    as_user="launchctl asuser $uid sudo -H -u $user"
    caffeinate -d -i -t 1700 3<&- &                                   # the panel must stay lit for the whole test (round 73: it went dark by itself)
    sleep 30
    for stretch in "as-it-is 0 165" "low-floors 1 165" "no-floors 2 165" "low-floors-60hz 1 60" "as-it-is-60hz 0 60"; do
        set -- $stretch
        sysctl debug.baldur_cpu_floors="$2" >/dev/null 2>&1
        $as_user /private/var/ngpu/bin/baldur-screens --rate "$3" >/dev/null 2>&1
        report "heat-$1.txt" 300 "sysctl debug.baldur_cpu_floors debug.baldur_cpu_load debug.baldur_mem; $as_user /private/var/ngpu/bin/baldur-screens --list | sed -n 1,2p; \
            pmset -g batt | tail -1; sleep 286; pmset -g batt | tail -1; pmset -g therm | tail -3; top -l 1 -n 6 -o cpu -stats pid,command,cpu | tail -7"
    done
    sysctl debug.baldur_cpu_floors=0 >/dev/null 2>&1
    $as_user /private/var/ngpu/bin/baldur-screens --rate 165 >/dev/null 2>&1
}

# baldur-lab-work=<minutes>: the benchmark for work (baldur-workbench, docs/performance.md) for so long and nothing else of a test, also with
# baldur-lab-apps=0. The word stands on the boot line that only the kernel's drivers read, so it comes from the device tree, as in tune.sh.
work=$({ sysctl -n kern.bootargs; ioreg -p IODeviceTree -n chosen -r -d 1 -w 0; } 2>/dev/null | sed -n 's/.*baldur-lab-work=\([0-9][0-9]*\).*/\1/p' | head -1)
work=${work:-0}

# With a Metal plug-in that counts its compiles (patches/nmshader; any other leaves this out): what the first start of a program costs. A short form of
# the benchmark with an empty shader cache of its own, in turn with the second compile of every vertex shader ("before", NM_AIR_VS_BINNING=1) and without
# it, then once more from the cache. After the long run, whose first round is a first start, too, and would be none after these. The first of them does
# not count: the short form has pictures of another size, for which Core Image and macOS's compiler have nothing yet. Up to 25 s each, and none begins
# later than 55 s after the long run's latest end, because the reports are due. The user's own shader cache is not touched.
first_starts() {
    grep -q NM_AIR_VS_BINNING /Library/GPUBundles/NMAdrenoMetal.bundle/Contents/MacOS/NMAdrenoMetal 2>/dev/null || return
    said=/private/var/tmp/baldur-shaders
    cache=/private/var/tmp/baldur-shader-cache
    rm -rf "$cache"
    : >"$said"
    for turn in "0 not-counted" "1 before" "0 after" "0 after" "1 before" "0 from-the-cache"; do
        [ $(($(date +%s) - started)) -lt $((120 + work * 60 + 55)) ] || break
        [ "${turn#* }" = from-the-cache ] || rm -rf "$cache"
        limited 25 launchctl asuser "$uid" sudo -H -u "$user" env NM_AIR_VS_BINNING="${turn% *}" NATIVE_METAL_CACHE_DIR="$cache" NATIVE_METAL_LOG_CACHE=1 \
            /usr/bin/time -p "$tool" --quick --only coreimage,mps,lanes,faces >"$said.out" 2>"$said.err"
        { echo "${turn#* }: $(sed -n 's/^real  *//p' "$said.err") s"; sed -n 's/.*shaders at the end: /    /p' "$said.err"
            grep 'ms  \|verdict' "$said.out" | cut -c1-60 | sed 's/^/    /'; } >>"$said"
    done
    report first-starts.txt 5 "cat $said"
    rm -rf "$cache" "$said" "$said.out" "$said.err"
    # Here and not in collect, which a test with baldur-lab=900 does not reach. What each program compiled and what it took from the cache: 10 s after
    # its last compile and at its end; and whether one of them crashed.
    report shader-crashes.tar.gz 20 'boot=$(sysctl -n kern.bootsessionuuid)
        find /Library/Logs/DiagnosticReports /Users/*/Library/Logs/DiagnosticReports -name "*.ips" -exec grep -li "$boot" {} + 2>/dev/null |
            head -60 | tar czf - -T - 2>/dev/null'
    report shaders.txt 60 "log show --last boot --style compact --predicate 'subsystem == \"org.unixnu.nativemetal\" && eventMessage BEGINSWITH \"nmv2-shaders\"' | head -1500"
}

workbench() {
    tool=/private/var/ngpu/bin/baldur-workbench
    desktop_there && console_user && [ -x "$tool" ] || return
    # The video decoder comes about 110 s after macOS; a program that asks for it earlier stays with the processors.
    while [ $(($(date +%s) - started)) -lt 120 ]; do sleep 2; done
    caffeinate -d -i -t $((work * 60 + 120)) 3<&- &
    out=/private/var/tmp/baldur-work.txt
    seen=/private/var/tmp/baldur-work-kernel.txt
    rm -f "$out" "$seen"
    : >"$seen"
    limited $((work * 60 + 45)) launchctl asuser "$uid" sudo -H -u "$user" env NATIVE_METAL_LOG_CACHE=1 "$tool" --steady "$work" --kernel-log "$seen" >"$out" 2>"$out.plug-in" &
    job=$!
    n=0
    while kill -0 "$job" 2>/dev/null; do
        # The GPU's clock and temperatures and its restarts are in the kernel's log only, which the tool, run by the user, may not read.
        lines=$(dmesg | grep -a 'iceland-gpu\] live L\|GpuRecover: ')
        for one in 'live L' 'GpuRecover: hang #' 'the device is lost'; do echo "$lines" | grep -a "$one" | tail -1; done >"$seen.new"
        chmod 644 "$seen.new"
        mv "$seen.new" "$seen"
        sleep 10
        n=$((n + 1))
        [ $((n % 30)) -eq 0 ] && report "work-so-far-$((n / 6)).txt" 5 "cat $out"      # should macOS end before the test does
    done
    wait "$job"
    report work.txt 10 "cat $out; sed -n 's/.*shaders at the end: /shaders: /p' $out.plug-in"
    report work-kernel.txt 20 "dmesg | grep -a 'iceland-gpu\] live L\|iceland-gpu\] cap\|GpuRecover: \|GpuHang: \|thermal: \|BALDUR Load' | cut -c1-600"
    report work-plug-in.txt.gz 20 "{ head -c 200000 $out.plug-in; echo; echo ...; tail -c 1000000 $out.plug-in; } | gzip -1"
    rm -f "$out" "$out.plug-in" "$seen"
    first_starts
}

# baldur-lab-video=1: the video hardware (docs/baldur-video.md, "Video for sandboxed programs and the encoder") and nothing else of a test: a film in
# Safari, decoding from inside a sandbox, Metal's formats for HDR films, and last, because it may stop the video processor, encoding (baldur-video-enc=1).
# With baldur-lab-apps=0 the kernel says "mode 0", so the second of the restart comes from the boot line, too.
line_words=$({ sysctl -n kern.bootargs; ioreg -p IODeviceTree -n chosen -r -d 1 -w 0; } 2>/dev/null)
video=$(echo "$line_words" | sed -n 's/.*baldur-lab-video=\([0-9][0-9]*\).*/\1/p' | head -1)
video=${video:-0}
restart=$(echo "$line_words" | sed -n 's/.*baldur-lab=\([0-9][0-9]*\).*/\1/p' | head -1)
restart=${restart:-900}

driver_lines() {   # name: what the driver has said since the last time (the lines of its sessions)
    report "$1" 15 "dmesg | grep -a 'BALDUR Video' | tail -n +$((said + 1)) | tail -300 | cut -c1-500"
    said=$(dmesg | grep -ac 'BALDUR Video')
}
step() {   # name, seconds, shell command: only while enough of the test is left
    up=$(($(date +%s) - $(sysctl -n kern.boottime | sed 's/^{ sec = \([0-9]*\),.*/\1/')))
    if [ $((up + $2)) -gt $((restart - 40)) ]; then
        report "$1" 5 "echo not tried: no time left"
    else
        report "$1" "$2" "$3"
    fi
}

video_round() {
    film=/private/var/ngpu/bin/baldur-film-test
    clips='/Library/Application Support/BaldurVideo'
    desktop_there && console_user && [ -x "$film" ] || return
    me="launchctl asuser $uid sudo -H -u $user"
    caffeinate -d -i -t 900 3<&- &
    # The decoder comes about 110 s after macOS; a program that asks for it earlier stays with the processors.
    n=0
    while ! ioreg -r -d 1 -w 0 -c AppleVideoToolboxParavirtualizationDriver 2>/dev/null | grep -q class; do
        n=$((n + 1))
        [ "$n" -gt 100 ] && break
        sleep 2
    done
    sleep 5
    said=0
    d=/Users/Shared/baldur-video
    rm -rf "$d"
    mkdir -p "$d"
    chmod 777 "$d"
    report video-state.txt 40 "dmesg | grep -a 'addon /private/var/ngpu'; ls -ld /System/Library/Video/Plug-Ins/*Baldur* /private/var/ngpu/video; pgrep -lx VTDecoderXPCService
        ioreg -r -d 1 -w 0 -c AppleVideoToolboxParavirtualizationDriver | grep -c class
        $me $film --long $d/film.mov 70 '$clips/2-hevc-1080p.mov'; $me $film --long $d/avc.mov 20 '$clips/1-h264-720p.mov'
        $me $film --long $d/4k.mov 20 '$clips/4-hevc-4k-10bit.mov'"
    driver_lines video-state-kernel.txt
    # The memory test's first lines (baldur-more-memory, 44 s of the kernel's clock) while the ring still has them: this round writes so much that the
    # ring of 1 MiB had lost the first seconds by the end (round 130), and the lines that would have followed were not there to say why.
    report memory-kernel.txt 15 "dmesg | grep -a 'BALDUR MoreMemory' | cut -c1-500"

    # A film in Safari for 60 s. The page itself says how many pictures were shown and dropped; the desktop's watts beside it.
    cat >"$d/film.html" <<'PAGE'
<!doctype html><title>film</title><body style="margin:0;background:#222;color:#fff;font:20px sans-serif">
<video id=v preload=auto src="film.mov" autoplay muted loop playsinline style="width:100%"></video><div id=t></div>
<script>
const v = document.getElementById('v'), t = document.getElementById('t'), from = Date.now(); let told = false;
v.play().catch(() => {});
setInterval(() => {
  const q = v.getVideoPlaybackQuality(), s = Math.round((Date.now() - from) / 1000);
  t.textContent = `${s} s, at ${v.currentTime.toFixed(1)} s, ${v.videoWidth}x${v.videoHeight}, ${q.totalVideoFrames} pictures, ${q.droppedVideoFrames} dropped, error ${v.error ? v.error.code : 0}`;
  if (s >= 56 && !told) { told = true; new Image().src = 'http://127.0.0.1:8099/film?' + encodeURIComponent(t.textContent); }
}, 1000);
</script>
PAGE
    chmod 644 "$d/film.html"
    : >"$d/told.txt"
    step video-desktop.txt 40 "$me $film --meter sleep 20"
    limited 100 /bin/sh -c "nc -l 127.0.0.1 8099 >$d/told.txt" &
    $me open -a Safari "$d/film.html"
    sleep 5
    step video-safari.txt 90 "$me $film --meter sleep 55; head -1 $d/told.txt | sed 's/%20/ /g; s/%2C/,/g'"
    pkill -x Safari
    pkill -x nc
    sleep 4
    driver_lines video-safari-kernel.txt

    # From inside a sandbox. The line "vt: owner pid N name ..." must name VTDecoderXPCService.
    step video-sandbox.txt 160 "$me /private/var/ngpu/bin/baldur-video-test --sandbox --limit 150"
    driver_lines video-sandbox-kernel.txt
    step video-layers.txt 40 "$me $film --layers"

    # Encoding. First two seconds with nothing around it, then macOS's own export: from H.264, because avconvert copies a film that is HEVC already.
    step video-encode.txt 60 "$me $film --encode hardware '$clips/2-hevc-1080p.mov' $d/new.mov 12 && $me $film --compare '$clips/2-hevc-1080p.mov' $d/new.mov"
    driver_lines video-encode-kernel.txt
    step video-export.txt 120 "$me $film --meter avconvert -s $d/avc.mov -p PresetHEVC1920x1080 -o $d/export.mov --replace; $me $film --compare $d/avc.mov $d/export.mov"
    driver_lines video-export-kernel.txt
    step video-encode-10bit.txt 60 "$me $film --encode hardware '$clips/3-hevc-1080p-10bit.mov' $d/new10.mov 12 && $me $film --compare '$clips/3-hevc-1080p-10bit.mov' $d/new10.mov"
    driver_lines video-encode-10bit-kernel.txt
    step video-export-4k.txt 120 "$me $film --meter avconvert -s $d/4k.mov -p PresetHEVC1920x1080 -o $d/export4k.mov --replace; $me $film --compare $d/4k.mov $d/export4k.mov 0"
    driver_lines video-export-4k-kernel.txt
    # The same two seconds by the processors, for the difference, and whether the decoder still works after all that.
    step video-encode-software.txt 90 "$me $film --encode software '$clips/2-hevc-1080p.mov' $d/slow.mov 12"
    step video-after.txt 60 "$me /private/var/ngpu/bin/baldur-video-test --limit 50 --only 2-hevc"
    driver_lines video-after-kernel.txt
    step video-crashes.tar.gz 20 'boot=$(sysctl -n kern.bootsessionuuid)
        find /Library/Logs/DiagnosticReports /Users/*/Library/Logs/DiagnosticReports -name "*.ips" -exec grep -li "$boot" {} + 2>/dev/null | head -40 | tar czf - -T - 2>/dev/null'
    step video-log.txt.gz 60 "log show --last 14m --info --style compact --predicate 'process == \"VTDecoderXPCService\" || process == \"avconvert\" || process == \"baldur-film-test\"' | tail -c 3000000 | gzip -1"
    rm -rf "$d"
}

lab=0
started=0
bench=
while read -r word value <&3; do
    case $word in
    mode)
        lab=$value
        started=$(date +%s)
        # The kernel's first lines (its checks, the hang rule, the lift, the cache, the memory test) at 30 s, while the ring of 1 MiB still has them:
        # by the end of a round of ten minutes it begins at 48 to 50 s and they are gone (rounds 130 and 141). In every mode, before any benchmark.
        { sleep 30; report dmesg-early.txt 15 "dmesg | cut -c1-500"; : >"$early_told"; } 3<&- &
        if [ "$work" -gt 0 ]; then
            workbench 3<&- &
            bench=$!
        elif [ "$video" -gt 0 ]; then
            video_round 3<&- &
            bench=$!
        elif [ "$value" -eq 340 ]; then         # an earlier session's log and the keyboard on the lock screen, nothing else: under six minutes
            :
        elif [ "$value" -eq 430 ] || [ "$value" -eq 620 ]; then      # 620: with a film of the animations (baldur-pace=1)
            screens_and_keys 3<&- &
        elif [ "$value" -eq 760 ] || [ "$value" -eq 900 ] || [ "$value" -eq 1800 ]; then      # 900: with the boost round as well; 1800: waits for a real monitor
            animations 3<&- &
        elif [ "$value" -eq 880 ]; then
            memory_path 3<&- &
        elif [ "$value" -eq 480 ]; then
            glass_pass 3<&- &
        elif [ "$value" -eq 610 ]; then
            mouse_round 3<&- &
        elif [ "$value" -eq 890 ] || [ "$value" -eq 891 ] || [ "$value" -eq 2250 ]; then
            frame_drops 3<&- &
        elif [ "$value" -eq 720 ]; then
            readback_round 3<&- &
        elif [ "$value" -eq 690 ]; then
            apps_look 3<&- &
        elif [ "$value" -eq 390 ]; then
            desktop_queue 3<&- &
        elif [ "$value" -eq 500 ]; then
            kernel_costs 3<&- &
            bench=$!
        elif [ "$value" -eq 1750 ]; then
            heat 3<&- &
        elif [ "$value" -gt 900 ]; then
            { exercise; showcase; soak "$value"; } 3<&- &
        elif [ "$value" -eq 450 ]; then         # the pictures for the README and nothing else: eight minutes
            { desktop_there && showcase; } 3<&- &
        elif [ "$value" -gt 0 ]; then
            exercise 3<&- &
        fi ;;
    collect)
        [ -n "$bench" ] && wait "$bench"        # one report at a time, and nothing beside the benchmark
        began=$(date +%s)
        [ "$lab" -eq 390 ] || [ "$lab" -eq 430 ] || [ "$lab" -eq 610 ] || [ "$lab" -eq 620 ] || [ "$lab" -eq 690 ] || [ "$lab" -eq 720 ] || [ "$lab" -eq 760 ] || [ "$lab" -eq 890 ] || [ "$lab" -eq 891 ] || [ "$lab" -eq 900 ] || [ "$lab" -eq 1750 ] || [ "$lab" -eq 1800 ] || [ "$lab" -eq 2250 ] && continue
        if [ "$lab" -eq 340 ]; then earlier; else collect; fi
        if [ "$lab" -gt 900 ] || [ "$lab" -eq 340 ]; then lock_screen $((lab - value)) "$began"
        elif [ "$lab" -gt 0 ]; then power_key $((lab - value)) "$began"; fi ;;
    esac
done
