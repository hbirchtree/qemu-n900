#!/bin/sh
# Boot CM11 on -M i9300, tap through the setup wizard (emulator only) and
# take a screenshot of the home screen.
# usage: cm11-to-home.sh WORKDIR BOOTDIR EMMC OUT.png
T=$(cd "$(dirname "$0")" && pwd)
W=$1 B=$2 E=$3 OUT=$4
mkdir -p "$W"
WORK=$W APPEND="loglevel=1" "$T/run-android-i9300.sh" "$B" "$E" -d guest_errors -D "$W/guest.log" > /dev/null 2>&1 &
QP=$!
echo $QP > "$W/qemu.pid"
sh() { timeout 1000 python3 -I "$T/android-shell.py" "$W/serial.sock" --timeout 900 "$@" > /dev/null 2>&1; }
shot() { python3 -I "$T/hmp.py" "$W/mon.sock" "screendump $W/s.ppm" > /dev/null; python3 -I "$T/ppm2png.py" "$W/s.ppm" "$1" 2; rm -f "$W/s.ppm"; }
sleep 40
shot "$W/bootanim.png"
sh 'while [ "$(getprop sys.boot_completed)" != 1 ]; do sleep 2; done; settings put system screen_off_timeout 2147483647; svc power stayon true'
sleep 30
shot "$W/wizard.png"
for t in next next next skip next next next next next next next; do
  case $t in next) sh 'input tap 660 1240' ;; skip) sh 'input tap 160 1222' ;; esac
  sleep 25
done
shot "$OUT"
