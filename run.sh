#!/bin/sh
# Start the emulated N900. Extra arguments go to QEMU, for example:
#   ./run.sh -display none
#   ./run.sh -d trace:n900_gles_call -D gl.log
#   N900_SHELL=1 ./run.sh -serial null -serial mon:stdio    # root shell
# Changes are kept in images/{flash,emmc}.qcow2; delete both for a fresh phone.
set -e
cd "$(dirname "$0")"
PATH=$PWD/qemu/build:$PATH      # qemu-img
for disk in flash emmc; do
    [ -e images/$disk.qcow2 ] || qemu-img create -q -f qcow2 \
        -b "$PWD/images/$disk.img" -F raw images/$disk.qcow2
done

# Network, if QEMU was built with libslirp, with a proxy for HTTPS sites that
# no longer accept the phone's old SSL (https/https_proxy.py)
case " $* " in
*" -nic "*|*" -net "*|*" -netdev "*) ;;
*)  if qemu/build/qemu-system-arm -M n900 -netdev help | grep -qx user; then
        proxy=tcp:10.0.2.100:8080-cmd:https/https_proxy.py
        set -- -nic "user,guestfwd=$proxy" "$@"
    fi ;;
esac

exec qemu/build/qemu-system-arm -M n900 \
    -kernel images/pr13/00-kernel-2.6.28-20103103+0m5.bin \
    -initrd guest/initramfs.cpio \
    -append "console=ttyS2,115200n8 ubi.mtd=rootfs${N900_SHELL:+ N900_SHELL=1}" \
    -drive if=mtd,file=images/flash.qcow2,format=qcow2 \
    -drive if=sd,file=images/emmc.qcow2,format=qcow2 "$@"
