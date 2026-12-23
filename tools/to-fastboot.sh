#!/bin/bash
# Android (with root) into fastboot, at the first try. usage: to-fastboot.sh
# `adb reboot bootloader` often ends in Android again. The reason: before every restart Android's battery driver tells the battery processor that the
# system goes (battery_chg_reboot_notify, notice 0x47), and after the reset the power chips lose their supply up to three times (UVLO, SMPL in
# /sys/kernel/debug/ipc_logging/pmic_pon/log); the restart reason is lost with it. A reset without that notice comes up cleanly.
# So: file systems written and read-only, the reason where Android's own driver writes it (pmk8850 sdam@7100, byte 0x48, bits 1..7, 2 = bootloader),
# then the reset. For the TB323FU only: another board keeps the reason elsewhere, and the script stops if it does not find it here.
infastboot() { fastboot devices 2>/dev/null | grep -q fastboot; }
infastboot && exit 0
R='N=/sys/bus/nvmem/devices/spmi_sdam1/nvmem
readlink -f $N | grep -q "pmk8850@0:sdam@7100" && [ "$(od -An -tx1 /proc/device-tree/soc/arbiter@c400000/spmi@c426000/pmk8850@0/sdam@7100/restart@48/bits | tr -d " ")" = 0000000100000007 ] || { echo "not where the TB323FU keeps it"; exit 1; }
sync; sync; echo u > /proc/sysrq-trigger; sleep 1
printf "\004" | dd of=$N bs=1 seek=72 count=1 conv=notrunc 2>/dev/null
echo b > /proc/sysrq-trigger'
printf '%s\n' "$R" | timeout 20 adb shell "su -c sh" | tr -d '\r'
for i in $(seq 1 45); do infastboot && { echo "$(date +%T) in fastboot after $i s"; exit 0; }; sleep 1; done
echo "$(date +%T) not in fastboot"; exit 1
