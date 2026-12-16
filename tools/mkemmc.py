#!/usr/bin/env python3
"""Build an N900 eMMC image for QEMU.

Same partitions as on the phone, but smaller: MyDocs (FAT), /home (ext3) and
swap. Maemo fills /home by itself on the first boot. Files given with --copy
are put into MyDocs. Needs mke2fs, mkswap and mtools; no root privileges.
"""
import argparse
import os
import shutil
import struct
import subprocess
import tempfile

MIB = 1024 * 1024
SECTOR = 512


def run(*cmd):
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL)


def tool(name):
    return shutil.which(name) or f"/usr/sbin/{name}"


def make_partition(tmp, name, size, *command):
    path = os.path.join(tmp, name)
    with open(path, "wb") as f:
        f.truncate(size)
    run(*command, path)
    return path


def copy_into(out, path, offset):
    """Copy without writing blocks of zeros, so that the image stays sparse"""
    with open(path, "rb") as f:
        while chunk := f.read(MIB):
            if chunk.strip(b"\0"):
                out.seek(offset)
                out.write(chunk)
            offset += len(chunk)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--mydocs", metavar="IMAGE",
                    help="FAT image from Nokia's eMMC firmware; default: empty")
    ap.add_argument("--copy", metavar="FILE", action="append", default=[])
    ap.add_argument("--home", metavar="DIRECTORY",
                    help="contents of /home, with their owners; default: none")
    ap.add_argument("--size", type=int, default=4096, metavar="MIB",
                    help="total size, a power of two (default: %(default)s)")
    ap.add_argument("output")
    args = ap.parse_args()

    total = args.size * MIB
    swap, home = 768 * MIB, 2048 * MIB
    if args.size & (args.size - 1) or total < swap + home + 512 * MIB:
        ap.error("the size must be a power of two and at least 4096")
    fat = total - home - swap - MIB

    with tempfile.TemporaryDirectory(
            dir=os.path.dirname(os.path.abspath(args.output))) as tmp:
        fat_img = make_partition(
            tmp, "mydocs", fat, tool("mformat"), "-F", "-v", "Nokia N900",
            "-T", str(fat // SECTOR), "-h", "64", "-s", "32", "-i")
        if args.mydocs:
            # Nokia's image is a smaller file system: copy the files
            src = os.path.join(tmp, "src")
            os.mkdir(src)
            run(tool("mcopy"), "-s", "-n", "-i", args.mydocs, "::/", src)
            entries = [os.path.join(src, e) for e in os.listdir(src)]
            run(tool("mcopy"), "-s", "-o", "-i", fat_img, *entries, "::/")
        for path in args.copy:
            run(tool("mcopy"), "-o", "-i", fat_img, path, "::/")
        home_img = make_partition(
            tmp, "home", home, tool("mke2fs"), "-q", "-F", "-t", "ext3",
            "-I", "128", "-O", "^ext_attr", "-m", "1",
            *(["-d", args.home] if args.home else []))
        swap_img = make_partition(tmp, "swap", swap, tool("mkswap"))

        start = MIB
        table = b""
        with open(args.output, "wb") as out:
            out.truncate(total)
            for path, size, kind in ((fat_img, fat, 0x0C),
                                     (home_img, home, 0x83),
                                     (swap_img, swap, 0x82)):
                copy_into(out, path, start)
                table += struct.pack("<B3sB3sII", 0, b"\xfe\xff\xff", kind,
                                     b"\xfe\xff\xff", start // SECTOR,
                                     size // SECTOR)
                start += size
            out.seek(446)
            out.write(table.ljust(64, b"\0") + b"\x55\xaa")


if __name__ == "__main__":
    main()
