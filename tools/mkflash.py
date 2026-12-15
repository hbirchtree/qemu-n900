#!/usr/bin/env python3
"""Build an N900 OneNAND image for QEMU from unpacked firmware parts.

The image holds 256 MiB of main area followed by 8 MiB of spare area, all
erased (0xff) except for the partitions given. Output is a sparse-free raw
file; keep it pristine and run from a qcow2 overlay:

    qemu-img create -f qcow2 -b flash.img -F raw flash.qcow2
"""
import argparse

MIB = 1024 * 1024
MAIN_SIZE = 256 * MIB
SPARE_SIZE = MAIN_SIZE // 32

# name: (offset, size), as in the tags QEMU passes to the kernel
PARTITIONS = {
    "bootloader": (0x00000000, 0x00020000),
    "config": (0x00020000, 0x00060000),
    "log": (0x00080000, 0x00040000),
    "kernel": (0x000C0000, 0x00200000),
    "initfs": (0x002C0000, 0x00200000),
    "rootfs": (0x004C0000, 0x0FB40000),
}


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    for name in PARTITIONS:
        ap.add_argument(f"--{name}", metavar="FILE")
    ap.add_argument("output")
    args = ap.parse_args()

    blank = b"\xff" * MIB
    with open(args.output, "wb") as out:
        for _ in range((MAIN_SIZE + SPARE_SIZE) // MIB):
            out.write(blank)
        for name, (offset, size) in PARTITIONS.items():
            path = getattr(args, name)
            if not path:
                continue
            with open(path, "rb") as f:
                data = f.read()
            if len(data) > size:
                ap.error(f"{path} is too big for {name}: {len(data)} > {size}")
            out.seek(offset)
            out.write(data)


if __name__ == "__main__":
    main()
