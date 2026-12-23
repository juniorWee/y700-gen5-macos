#!/bin/sh
# Runs as root at every boot (org.unixnu.baldur-desktop): what makes the desktop needlessly slow or gets in the way on this tablet.
# launchd remembers the disabled jobs; the preferences are written once, so later changes in System Settings stay.
done=/private/var/db/.baldur-desktop-tuned-1
reports=/private/var/db/.baldur-old-reports-2
power=/private/var/db/.baldur-power-2
apps=/private/var/db/.baldur-no-relaunch-1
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
# The template keeps the display on with "caffeinate -d -i -s", which would also hide from Y700.app whether a film keeps it on. Y700.app turns
# the panel dark when nobody is there; macOS's own display sleep and its screen saver stay off, because both lock the screen and there is no
# keyboard to type the password on. The system does not sleep: this board cannot wake from that yet.
for plist in $(/usr/bin/grep -l caffeinate /Library/LaunchDaemons/*.plist /Library/LaunchAgents/*.plist 2>/dev/null); do
    label=$(/usr/libexec/PlistBuddy -c 'Print :Label' "$plist" 2>/dev/null) || continue
    /bin/launchctl disable "system/$label"
    /bin/launchctl bootout "system/$label" 2>/dev/null
done
/usr/bin/pmset -a sleep 0 disablesleep 1 >/dev/null 2>&1
if [ ! -e "$power" ]; then
    /usr/bin/pmset -a displaysleep 0 lowpowermode 0 >/dev/null 2>&1
    /usr/bin/sudo -H -u "$user" /usr/bin/defaults -currentHost write com.apple.screensaver idleTime -int 0
    /usr/bin/touch "$power"
fi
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
as() { /usr/bin/sudo -H -u "$user" "$@"; }
# Setup Assistant, which was skipped, gives the whole system the owner's language: services and the login window take it from here.
if ! /usr/bin/defaults read /Library/Preferences/.GlobalPreferences AppleLanguages >/dev/null 2>&1; then
    language=$(as /usr/bin/defaults read -g AppleLanguages 2>/dev/null | /usr/bin/sed -n 's/^ *"\{0,1\}\([A-Za-z][A-Za-z0-9-]*\)"\{0,1\},\{0,1\}$/\1/p' | /usr/bin/head -1)
    [ -n "$language" ] && /usr/bin/defaults write /Library/Preferences/.GlobalPreferences AppleLanguages -array "$language"
fi
# No apps from the last session at login: a test ends in a sudden restart, so what the test had opened came back at every start. Asked for in
# macOS's own restart window ("reopen windows"), it still works, because that sets TALLogoutSavesState.
if [ ! -e "$apps" ]; then
    as /usr/bin/defaults write com.apple.loginwindow TALLogoutSavesState -bool false
    as /usr/bin/defaults write com.apple.loginwindow LoginwindowLaunchesRelaunchApps -bool false
    /usr/bin/touch "$apps"
fi
if [ "$(as /usr/bin/defaults read com.apple.loginwindow TALLogoutSavesState 2>/dev/null)" != 1 ]; then
    as /usr/bin/defaults -currentHost delete com.apple.loginwindow TALAppsToRelaunchAtLogin 2>/dev/null
fi
[ -e "$done" ] && exit 0
as /usr/bin/defaults write com.apple.CrashReporter DialogType none
as /usr/bin/defaults write -g NSAutomaticWindowAnimationsEnabled -bool false
as /usr/bin/defaults write com.apple.dock launchanim -bool false
as /usr/bin/defaults write com.apple.dock expose-animation-duration -float 0
/usr/bin/touch "$done"
/usr/bin/logger -t BaldurDesktop "tuned for $user"
