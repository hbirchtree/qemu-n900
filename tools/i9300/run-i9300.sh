#!/bin/sh
# Boot the i9300 machine with the postmarketOS kernel and a busybox initramfs.
# usage: run-i9300.sh [extra qemu args...]
# IMAGES: the folder with zImage, exynos4412-i9300.dtb and initramfs.cpio.gz
# (default images/i9300); QEMU: the binary (default qemu/build/qemu-system-arm).
# GPU_SPEED: full (default) or device, as in run-android-i9300.sh.
T=$(cd "$(dirname "$0")" && pwd)
D=$(cd "$T/../.." && pwd)
IMAGES=${IMAGES:-$D/images/i9300}
exec "${QEMU:-$D/qemu/build/qemu-system-arm}" -M i9300,audiodev=snd -audiodev "${AUDIO:-none},id=snd" \
    ${GPU_SPEED:+-global mali400.speed=$GPU_SPEED} \
    -kernel "$IMAGES/zImage" -dtb "$IMAGES/exynos4412-i9300.dtb" \
    -initrd "$IMAGES/initramfs.cpio.gz" \
    -append "console=ttySAC2,115200 loglevel=7 ${APPEND}" \
    "$@"
