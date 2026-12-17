#!/usr/bin/env python3
"""Prepare Maemo Leste for the emulator.

IMAGE is its image for the N900, already unpacked:
maemo-leste-*-n900-*.img from https://maedevu.maemo.org/images/n900/. It is
only read, but has to stay where it is. Then start it with

    CONFIG=config.leste.example.yml ./run.sh

Needs debugfs from e2fsprogs.
"""
import argparse
import os
import struct
import subprocess
import sys

PROJECT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HEADER = 64             # of U-Boot's uImage


def main():
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    ap.add_argument("image", metavar="IMAGE")
    ap.add_argument("output", nargs="?", metavar="OUTPUT",
                    default=os.path.join(PROJECT, "images", "leste"),
                    help="directory for the result (images/leste)")
    args = ap.parse_args()

    with open(args.image, "rb") as f:
        table = f.read(512)
    if table[510:] != b"\x55\xaa":
        sys.exit(f"{args.image} is not an unpacked image of a memory card")
    start = struct.unpack("<I", table[446 + 8:446 + 12])[0] * 512

    # The kernel with its device tree, for the phone's own loader
    kernel = subprocess.run(
        ["debugfs", "-R", "cat /uImage", f"{args.image}?offset={start}"],
        check=True, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL).stdout
    if kernel[:4] != b"\x27\x05\x19\x56":
        sys.exit(f"{args.image} has no uImage in its first partition")

    os.makedirs(args.output, exist_ok=True)
    with open(os.path.join(args.output, "zImage"), "wb") as f:
        f.write(kernel[HEADER:])
    card = os.path.join(args.output, "sd.img")
    if os.path.lexists(card):
        os.unlink(card)
    os.symlink(os.path.abspath(args.image), card)
    print("Ready: CONFIG=config.leste.example.yml ./run.sh")


if __name__ == "__main__":
    main()
