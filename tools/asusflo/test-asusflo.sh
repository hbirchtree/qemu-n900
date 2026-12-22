#!/bin/sh
# Repeatable asusflo test: boot to the eMMC root, four cores, modetest, and
# kmscube on the Adreno 320 and with llvmpipe on the panel.
# usage: test-asusflo.sh [workdir] [kmscube seconds]
# IMAGES (default images/asusflo) has zImage, qcom-apq8064-asus-nexus7-flo.dtb,
# initramfs.cpio.gz and emmc.img (the Alpine root with Mesa and kmscube, opened
# with snapshot=on); QEMU: the binary (default qemu/build/qemu-system-arm).
D=$(cd "$(dirname "$0")" && pwd)
exec python3 "$D/asusflo-test.py" "$@"
