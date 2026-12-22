#!/bin/sh
# Boot the i9300 with the Alpine root on the microSD card, run kmscube on
# lima for a while, screendump the panel and check that it shows more than
# the boot logo (a mostly grey frame with a coloured cube).
#
# usage: test-kmscube.sh [seconds of kmscube, default 30]
#                        [seconds of CPU-heavy load afterwards, default 0]
#                        [seconds of idling afterwards, default 0]
# The kernel log is checked for RCU stalls, lockups and oopses.
# Exit status 0 on success.  Work files go to WORK (default ./test-kmscube).
# IMAGES (default images/i9300) has zImage, exynos4412-i9300.dtb,
# initramfs.cpio.gz, sd.img (the Alpine root with Mesa and kmscube) and
# emmc.img, see docs/system/arm/exynos.rst in QEMU; both disks are opened
# with snapshot=on.  QEMU: the binary (default qemu/build/qemu-system-arm).
set -u
T=$(cd "$(dirname "$0")" && pwd)
D=$(cd "$T/../.." && pwd)
IMAGES=${IMAGES:-$D/images/i9300}
RUN=${1:-30}
LOAD=${2:-0}
IDLE=${3:-0}
W=${WORK:-$PWD/test-kmscube}
mkdir -p "$W"
rm -f "$W"/serial.sock "$W"/qmp.sock "$W"/mon.sock "$W"/serial.log "$W"/screen.ppm

# QEMU_WRAPPER, e.g. "taskset -c 0,1", runs QEMU on a busy or small host
APPEND=sdroot ${QEMU_WRAPPER:-} "$T/run-i9300.sh" -display none \
    -chardev socket,id=s,path="$W/serial.sock",server=on,wait=off,logfile="$W/serial.log" \
    -serial chardev:s -qmp unix:"$W/qmp.sock",server=on,wait=off \
    -monitor unix:"$W/mon.sock",server=on,wait=off \
    -drive if=sd,index=0,format=raw,file="$IMAGES/sd.img",snapshot=on \
    -drive if=sd,index=1,format=raw,file="$IMAGES/emmc.img",snapshot=on \
    ${QEMU_ARGS:-} > "$W/qemu.out" 2>&1 &
QPID=$!
trap 'kill $QPID 2>/dev/null' EXIT

python3 -I "$T/i9300-session.py" "$W" "$RUN" "$LOAD" "$IDLE"
STATUS=$?
kill $QPID 2>/dev/null
wait $QPID 2>/dev/null
exit $STATUS
