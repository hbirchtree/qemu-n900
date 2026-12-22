#!/bin/sh
# Boot an Android image for the Galaxy S III (GT-I9300) on -M i9300.
#
# usage: run-android-i9300.sh BOOTDIR EMMC_IMAGE [extra qemu args...]
#
# BOOTDIR is a boot.img unpacked with unpackbootimg.py (kernel, ramdisk,
# info.txt with the command line); EMMC_IMAGE is a disk built with
# mkandroid-emmc.py.  The eMMC is opened with snapshot=on, so the image is
# never written; set PERSIST=1 to keep changes.
#
# The serial console (ttySAC2, with init's root-less "console" shell on
# userdebug builds) is a socket, WORK/serial.sock, logged to
# WORK/serial.log; the monitor is WORK/mon.sock.  WORK defaults to
# ./android-run.  Talk to the shell with android-shell.py, which drains the
# socket; a client that connects and stops reading blocks the guest.
#
# AUDIO is the audio backend (default none, e.g. "pa"). Environment: QEMU (the binary, default qemu/build/qemu-system-arm of maemo-qemu),
# FORMAT (of EMMC_IMAGE, default raw), WORK, PERSIST, APPEND (extra kernel arguments, e.g.
# "loglevel=1" to keep kernel messages off the console), DISPLAY_OPT
# (default "-display none"; e.g. "-display gtk").
# GPU_SPEED (unset: the QEMU default): full draws as fast as this computer can; device
# makes each GPU job take as long as on a Galaxy S III's Mali-400 at the
# clock its DVFS chose (a job this computer needs longer for is still
# late).  Same meaning as real_drivers.gpu_speed in the N900 launcher.
set -e
T=$(cd "$(dirname "$0")" && pwd)
D=$(cd "$T/../.." && pwd)
BOOT=$1
EMMC=$2
shift 2
WORK=${WORK:-$PWD/android-run}
mkdir -p "$WORK"
rm -f "$WORK/serial.sock" "$WORK/mon.sock"
CMDLINE=$(sed -n 's/^cmdline=//p' "$BOOT/info.txt")
SNAP=,snapshot=on
[ -n "$PERSIST" ] && SNAP=
exec "${QEMU:-$D/qemu/build/qemu-system-arm}" -M i9300,audiodev=snd -audiodev "${AUDIO:-none},id=snd" \
    ${GPU_SPEED:+-global mali400.speed=$GPU_SPEED} \
    -kernel "$BOOT/kernel" -initrd "$BOOT/ramdisk" \
    -append "$CMDLINE $APPEND" \
    -drive if=sd,index=1,format=${FORMAT:-raw},file="$EMMC"$SNAP \
    -chardev socket,id=ser,path="$WORK/serial.sock",server=on,wait=off,logfile="$WORK/serial.log" \
    -serial chardev:ser \
    -monitor unix:"$WORK/mon.sock",server,nowait \
    ${DISPLAY_OPT:--display none} \
    "$@"
