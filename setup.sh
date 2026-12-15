#!/bin/bash
#
#   ./setup.sh                         fetch QEMU, apply our patches, build
#   ./setup.sh firmware MAIN EMMC      make disk images from Nokia's firmware
#
# MAIN is RX-51_2009SE_20.2010.36-2_PR_COMBINED_MR0_ARM.bin (PR1.3) and EMMC
# is RX-51_2009SE_10.2010.13-2.VANILLA_PR_EMMC_MR0_ARM.bin. They are only read.

set -euo pipefail

QEMU_VERSION=v11.1.4
QEMU_URL=${QEMU_URL:-https://github.com/qemu/qemu.git}
JOBS=${JOBS:-$(nproc)}

build() {
    cd "$(dirname "$0")"
    # Without these, QEMU would build, but Maemo's desktop would not start
    if ! pkg-config --exists egl glesv2; then
        echo "Missing EGL or OpenGL ES headers, see README.md" >&2
        exit 1
    fi
    if [ ! -e qemu ]; then
        git clone --depth 1 --branch $QEMU_VERSION "$QEMU_URL" qemu
        git -C qemu switch -q -c n900
        # Applying patches as commits needs some identity
        git -C qemu config user.name > /dev/null ||
            git -C qemu config user.name "N900 emulator"
        git -C qemu config user.email > /dev/null ||
            git -C qemu config user.email "n900@localhost"
        git -C qemu am -q "$PWD"/patches/qemu/*.patch
    fi
    if [ ! -e qemu/build/build.ninja ]; then
        mkdir -p qemu/build
        # Builds libslirp, for networking, if the system does not have it
        (cd qemu/build && ../configure --target-list=arm-softmmu \
            --disable-docs --enable-slirp "$@")
    fi
    make -C guest
    ninja -C qemu/build -j "$JOBS" qemu-system-arm qemu-img
    echo "Built. Next: ./setup.sh firmware MAIN EMMC, then ./run.sh"
}

firmware() {
    local main emmc
    main=$(realpath "$1")
    emmc=$(realpath "$2")
    cd "$(dirname "$0")"
    if [ -e images/flash.img ] || [ -e images/emmc.img ]; then
        echo "images/ already has disk images; move them away first" >&2
        exit 1
    fi
    tools/fiasco_unpack.py "$main" images/pr13
    tools/fiasco_unpack.py "$emmc" images/emmc
    tools/mkflash.py --kernel images/pr13/00-kernel-*.bin \
        --rootfs images/pr13/01-rootfs-*.bin images/flash.img
    tools/mkemmc.py --mydocs images/emmc/00-mmc-*.bin images/emmc.img
    echo "Ready: ./run.sh"
}

case ${1:-} in
firmware)
    [ $# -eq 3 ] || { sed -n '3,7s/^# *//p' "$0"; exit 1; }
    firmware "$2" "$3" ;;
-h|--help)
    sed -n '3,7s/^# *//p' "$0" ;;
*)  build "$@" ;;
esac
