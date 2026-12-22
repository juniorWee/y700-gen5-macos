#!/bin/sh
# Runs as root at every boot (org.unixnu.baldur-desktop): what makes the desktop needlessly slow or gets in the way on this tablet.
# launchd remembers the disabled jobs; the preferences are written once, so later changes in System Settings stay.
done=/private/var/db/.baldur-desktop-tuned-1
reports=/private/var/db/.baldur-old-reports-2
user=$(/usr/bin/defaults read /Library/Preferences/com.apple.loginwindow autoLoginUser 2>/dev/null) || exit 0
uid=$(/usr/bin/id -u "$user") || exit 0
# From onepluspad-2pro-macos image/disabled-jobs: jobs that respawn or download models this hardware cannot use.
for job in com.apple.modelcatalogd com.apple.prngseedd com.apple.security.xprotectd com.apple.endpointsecurity.endpointsecurityd; do
    /bin/launchctl disable "system/$job"
    /bin/launchctl bootout "system/$job" 2>/dev/null
done
/bin/launchctl disable "gui/$uid/com.apple.ModelCatalogAgent"
# At every login it opens a window about old crash reports; the reports themselves are still written.
/bin/launchctl disable "gui/$uid/com.apple.DiagnosticsReporter"
/usr/bin/mdutil -a -i off >/dev/null 2>&1   # Spotlight indexing, as UniXNU's own default
# Left behind by a screen locked at shutdown, it sends the next automatic login to the lock screen (seen on the Y700 Gen 4).
/usr/bin/defaults delete /Library/Preferences/com.apple.loginwindow autoLoginUserScreenLocked 2>/dev/null
# WindowServer's crashes from the images without a GPU driver: gone once, so every report found later is from a newer image.
if [ ! -e "$reports" ]; then
    for directory in /Library/Logs/DiagnosticReports /Library/Logs/DiagnosticReports/Retired; do
        /bin/rm -f "$directory"/WindowServer-*.ips "$directory"/.WindowServer-*.ips
    done
    /usr/bin/touch "$reports"
fi
# The template's zone is US/Pacific; the tablet's Android uses Asia/Shanghai. A zone chosen later in System Settings stays.
case $(/usr/bin/readlink /etc/localtime) in
    *US/Pacific) /bin/ln -sfh /var/db/timezone/zoneinfo/Asia/Shanghai /etc/localtime ;;
esac
[ -e "$done" ] && exit 0
as() { /usr/bin/sudo -H -u "$user" "$@"; }
as /usr/bin/defaults write com.apple.CrashReporter DialogType none
as /usr/bin/defaults write -g NSAutomaticWindowAnimationsEnabled -bool false
as /usr/bin/defaults write com.apple.dock launchanim -bool false
as /usr/bin/defaults write com.apple.dock expose-animation-duration -float 0
/usr/bin/touch "$done"
/usr/bin/logger -t BaldurDesktop "tuned for $user"
