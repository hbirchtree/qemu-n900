#!/usr/bin/env python3
"""Pull the kernel log and Android's logs out of a 3.0 kernel's memory,
from a running phone (its QEMU monitor socket) or from a RAM dump taken with
"pmemsave 0x40000000 SIZE FILE" (RAM starts at 0x40000000 on the i9300).
Nothing in the guest is touched; the guest keeps running.

usage: android-logs.py (--monitor SOCKET | --ram DUMP) --map System.map
                       [dmesg|main|system|events|radio]...

System.map comes from kallsyms-extract.py run on the kernel's Image.  The
logs print oldest first; logcat entries as "seconds.ms P/tag(pid): text".
"""
import argparse
import os
import re
import socket
import struct
import sys
import tempfile
import time

PAGE_OFFSET, PHYS_OFFSET = 0xc0000000, 0x40000000


class Monitor:
    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX)
        self.s.connect(path)
        self.s.settimeout(30)
        self.read_prompt()

    def read_prompt(self):
        out = b""
        while not out.endswith(b"(qemu) "):
            out += self.s.recv(65536)
        return out

    def cmd(self, line):
        self.s.sendall(line.encode() + b"\n")
        return self.read_prompt()

    def read(self, va, size):
        with tempfile.TemporaryDirectory(prefix="android-logs-") as d:
            path = os.path.join(d, "mem")
            self.cmd(f'pmemsave {va - PAGE_OFFSET + PHYS_OFFSET:#x} '
                     f'{size:#x} "{path}"')
            for _ in range(100):
                if os.path.exists(path) and os.path.getsize(path) == size:
                    break
                time.sleep(0.05)
            with open(path, "rb") as f:
                return f.read()


class Dump:
    def __init__(self, path):
        self.f = open(path, "rb")

    def read(self, va, size):
        self.f.seek(va - PAGE_OFFSET)
        return self.f.read(size)


def symbols(path):
    out = {}
    with open(path) as f:
        for line in f:
            p = line.split()
            if len(p) >= 3:
                out.setdefault(p[2], int(p[0], 16))
    return out


def dmesg(mem, syms):
    size = 1 << 17                      # CONFIG_LOG_BUF_SHIFT=17 (CM11)
    if "log_buf_len" in syms:
        n = struct.unpack("<I", mem.read(syms["log_buf_len"], 4))[0]
        if 4096 <= n <= 1 << 22 and not n & (n - 1):
            size = n
    buf = mem.read(syms["__log_buf"], size)
    end = struct.unpack("<I", mem.read(syms["log_end"], 4))[0]
    start = end % size
    text = (buf[start:] + buf[:start]).replace(b"\0", b"")
    return text.decode(errors="replace")


def logcat(mem, syms, name):
    """A logger_log starts with its buffer pointer; its size is the first
    power of two of at least 64 KiB among the following words"""
    head = mem.read(syms["log_" + name], 0x60)
    words = struct.unpack("<24I", head)
    buffer = words[0]
    size = next((w for w in words[1:] if w >= 65536 and not w & (w - 1)),
                262144)
    d = mem.read(buffer, size)
    prio = "VVDIWEFS"
    out = []
    i = 0
    while i + 20 <= len(d):
        # logger_entry: v1 has a 20-byte header (the second field is
        # padding), v2 names its header size there (24, with the euid)
        ln, hdr, pid, tid, sec, nsec = struct.unpack_from("<HHiiii", d, i)
        hdr = hdr or 20
        if 3 <= ln <= 4076 and hdr in (20, 24) and 0 < pid < 65536 and \
                0 <= nsec < 10**9 and 1e9 < sec < 4e9 and \
                i + hdr + ln <= len(d):
            msg = d[i + hdr:i + hdr + ln]
            if name == "events":
                tag = struct.unpack_from("<I", msg)[0] if ln >= 4 else 0
                out.append((sec, nsec, f"I/event {tag}({pid:5d}): "
                            f"{msg[4:].hex()}"))
                i += hdr + ln
                continue
            p = msg[0]
            parts = msg[1:].split(b"\0")
            if 2 <= p <= 7 and len(parts) >= 2:
                out.append((sec, nsec, "%s/%s(%5d): %s" % (
                    prio[p], parts[0].decode(errors="replace"), pid,
                    parts[1].decode(errors="replace").rstrip())))
                i += hdr + ln
                continue
        i += 1
    return "\n".join("%s.%03d %s" % (
        time.strftime("%H:%M:%S", time.gmtime(s)), n // 10**6, line)
        for s, n, line in sorted(out))


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawTextHelpFormatter)
    src = p.add_mutually_exclusive_group(required=True)
    src.add_argument("--monitor", metavar="SOCKET")
    src.add_argument("--ram", metavar="DUMP")
    p.add_argument("--map", required=True, metavar="System.map")
    p.add_argument("logs", nargs="*", default=["dmesg", "main", "system"],
                   choices=["dmesg", "main", "system", "events", "radio"])
    a = p.parse_args()
    syms = symbols(a.map)
    mem = Monitor(a.monitor) if a.monitor else Dump(a.ram)
    for name in a.logs:
        print(f"===== {name}")
        print(dmesg(mem, syms) if name == "dmesg" else logcat(mem, syms, name))


if __name__ == "__main__":
    sys.exit(main())
