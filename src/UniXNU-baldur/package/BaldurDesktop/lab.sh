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

exercise() {
    n=0
    while ! pgrep -qx Dock; do
        n=$((n + 1))
        [ "$n" -gt 120 ] && return
        sleep 2
    done
    sleep 15
    console_user || return
    for app in "System Settings" TextEdit Safari Chess; do
        launchctl asuser "$uid" sudo -H -u "$user" open -a "$app"
        sleep 20
    done
    launchctl asuser "$uid" sudo -H -u "$user" afplay -v 0.3 /System/Library/Sounds/Glass.aiff     # the log then has the speakers' figures
    # Dark and lit again, upside down and back: the kernel's log and its pictures say whether that worked.
    launchctl asuser "$uid" sudo -H -u "$user" open -a TextEdit
    sleep 5
    launchctl asuser "$uid" sudo -H -u "$user" notifyutil -p org.baldur.osk.toggle      # the on-screen keyboard, for the pictures
    sleep 6
    launchctl asuser "$uid" sudo -H -u "$user" notifyutil -p org.baldur.osk.room-test    # does a covered window make room, and come back
    sleep 29
    launchctl asuser "$uid" sudo -H -u "$user" notifyutil -p org.baldur.osk.hide
    sleep 2
    for change in "BaldurIdleDark yes" "BaldurIdleDark no" "BaldurTurn 270" "BaldurTurn 90"; do
        launchctl asuser "$uid" sudo -H -u "$user" /Applications/Y700.app/Contents/MacOS/Y700 --tell $change
        sleep 20
    done
    for app in "System Settings" TextEdit Safari Chess; do   # nothing of the test may stay for the next start
        pkill -x "$app"
    done
}

collect() {
    report system.txt 20 'uptime; sw_vers; sysctl kern.bootsessionuuid hw.memsize vm.swapusage vm.loadavg kern.boottime; date; vm_stat; df -h; mount
        pmset -g; pmset -g batt; ifconfig -a; ls -la /Library/GPUBundles /private/var/tmp/NMAdrenoMetal.cache | head -40
        ls /private/var/tmp/NMAdrenoMetal.cache/air-v3 2>/dev/null | wc -l; launchctl list | grep -v "^-.0"'
    report processes.txt 10 'ps axo pid,ppid,uid,%cpu,%mem,rss,state,etime,time,command'
    report top.txt 20 'top -l 2 -n 30 -s 4 -o cpu -stats pid,command,cpu,time,threads,mem,state'
    report windowserver-sample.txt 40 'sample WindowServer 3 5 -mayDie -file /dev/stdout'
    report ioreg.txt.gz 40 'ioreg -lw0 | gzip -1'
    console_user && report colours.txt 15 "launchctl asuser $uid sudo -H -u $user /Applications/Y700.app/Contents/MacOS/Y700 --colours"
    report hardware.txt 40 'system_profiler SPDisplaysDataType SPAudioDataType SPUSBDataType SPBluetoothDataType SPPowerDataType SPNetworkDataType'
    report bluetooth.txt 60 '/private/var/ngpu/bin/baldur-bt-status'
    report crashes.tar.gz 20 'boot=$(sysctl -n kern.bootsessionuuid)
        find /Library/Logs/DiagnosticReports /Users/*/Library/Logs/DiagnosticReports -name "*.ips" -exec grep -li "$boot" {} + 2>/dev/null |
            head -60 | tar czf - -T - 2>/dev/null'
    [ -x /private/var/ngpu/bin/baldur-video-test ] && report video.txt 170 '/private/var/ngpu/bin/baldur-video-test --limit 150'
    # Says whether a place was found and how exactly, never the place. With Location Services off it ends at once.
    [ -x /private/var/ngpu/bin/baldur-location ] && report location.txt 75 '/private/var/ngpu/bin/baldur-location test 60'
    report log.txt.gz 100 'log show --last boot --info --debug --style compact | gzip -1'
}

while read -r word value <&3; do
    case $word in
    mode) [ "$value" -gt 0 ] && exercise 3<&- & ;;
    collect) collect ;;
    esac
done
