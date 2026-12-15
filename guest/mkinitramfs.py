#!/usr/bin/env python3
"""Pack the guest overlay into an initramfs. Needs no privileges."""
import os
import sys

# file here: path it covers in Maemo's root filesystem
OVERLAY = {
    "libpvr2d.so": "/usr/lib/libpvr2d.so",
    "libIMGegl.so": "/usr/lib/libIMGegl.so",
    "libEGL.so": "/usr/lib/libEGL.so",
    "libGLESv2.so": "/usr/lib/libGLESv2.so",
    # Not part of the firmware, but of the package libgles1-sgx-img
    "libGLES_CM.so": "?/usr/lib/libGLES_CM.so",
    # Reports a modem without a SIM card instead of a broken modem
    "nomodem": "/usr/sbin/sscd",
    # Ethernet as a network for Maemo's connectivity daemon
    "libicd_network_ethernet.so": "+/usr/lib/icd2/libicd_network_ethernet.so",
    "gconf-tree.xml": "+/srv/%gconf-tree.xml",
    # Today's HTTPS sites, see https/https_proxy.py
    "../https/ca.pem": "+/srv/n900-https-ca.pem",
    "gconf-path": "/etc/gconf/2/path",
    "dnsmasq.conf": "/etc/dnsmasq.conf",
    # In place of the job for the video DSP
    "https-ca-job": "/etc/event.d/dsp",
}

# Programs replaced by one that just succeeds
SKIP = [
    "/usr/sbin/pvrsrvinit",         # loads firmware into the GPU
]


class Cpio:
    def __init__(self, out):
        self.out = out
        self.ino = 0

    def _pad(self):
        self.out.write(b"\0" * (-self.out.tell() % 4))

    def add(self, name, mode, data=b"", rdev=(0, 0)):
        self.ino += 1
        fields = [self.ino, mode, 0, 0, 1, 0, len(data), 0, 0, *rdev,
                  len(name) + 1, 0]
        self.out.write(b"070701" + b"".join(b"%08X" % f for f in fields))
        self.out.write(name.encode() + b"\0")
        self._pad()
        self.out.write(data)
        self._pad()


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    with open(sys.argv[1], "wb") as out:
        cpio = Cpio(out)
        for d in ("dev", "root", "overlay", "stage"):
            cpio.add(d, 0o40755)
        cpio.add("dev/console", 0o20600, rdev=(5, 1))
        with open(os.path.join(here, "init"), "rb") as f:
            cpio.add("init", 0o100755, f.read())
        listing = ""
        for path, dest in OVERLAY.items():
            name = os.path.basename(path)
            with open(os.path.join(here, path), "rb") as f:
                cpio.add(f"overlay/{name}", 0o100755, f.read())
            listing += f"/overlay/{name} {dest}\n"
        with open(os.path.join(here, "true"), "rb") as f:
            cpio.add("overlay/true", 0o100755, f.read())
        for dest in SKIP:
            listing += f"/overlay/true {dest}\n"
        cpio.add("overlay.list", 0o100644, listing.encode())
        cpio.add("TRAILER!!!", 0)


if __name__ == "__main__":
    main()
