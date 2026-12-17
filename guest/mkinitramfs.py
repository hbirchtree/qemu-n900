#!/usr/bin/env python3
"""Pack the guest overlay into an initramfs. Needs no privileges."""
import os
import sys
from xml.sax.saxutils import escape

# file here: path it covers in Maemo's root filesystem, with a sign in front
# for special cases, see apply_overlay in init.c
OVERLAY = {
    "libpvr2d.so": "/usr/lib/libpvr2d.so",
    "libIMGegl.so": "/usr/lib/libIMGegl.so",
    "libEGL.so": "/usr/lib/libEGL.so",
    "libGLESv2.so": "/usr/lib/libGLESv2.so",
    # Not part of the firmware, but of the package libgles1-sgx-img
    "libGLES_CM.so": "?/usr/lib/libGLES_CM.so",
    # Layout of the full-size keyboard, see keyboard.c
    "keyboard-layout": "/usr/share/X11/xkb/symbols/inet",
    # Reports a modem without a SIM card instead of a broken modem
    "nomodem": "/usr/sbin/sscd",
    # Ethernet as a network for Maemo's connectivity daemon
    "libicd_network_ethernet.so": "+/usr/lib/icd2/libicd_network_ethernet.so",
    "gconf-tree.xml": "+/srv/%gconf-tree.xml",
    "gconf-tree-wifi.xml": "+/srv/%gconf-tree.xml",
    # Answers for a few devices in every program, see preload_list in init.c
    "libn900-devices.so": "+/srv/libn900-devices.so",
    # Today's HTTPS sites, see https/https_proxy.py
    "../https/ca.pem": "+/srv/n900-https-ca.pem",
    "gconf-path": "/etc/gconf/2/path",
    "dnsmasq.conf": "/etc/dnsmasq.conf",
    # In place of the job for the video DSP
    "https-ca-job": "/etc/event.d/dsp",
}

# Files that depend on which of Maemo's own drivers are in use: G and W are for
# the GPU and Wi-Fi, small letters for our replacements
CONDITIONS = {
    "libpvr2d.so": "g",
    "libIMGegl.so": "g",
    "libEGL.so": "g",
    "libGLESv2.so": "g",
    "libGLES_CM.so": "g",
    "/usr/sbin/pvrsrvinit": "g",
    "libicd_network_ethernet.so": "w",
    "gconf-tree.xml": "w",
    "gconf-tree-wifi.xml": "W",
}

# Programs replaced by one that just succeeds
SKIP = [
    "/usr/sbin/pvrsrvinit",         # loads firmware into the GPU
]


def package_sources(path):
    """
    Turn the user's list of package sources, in apt's format, into the files
    that replace Maemo's: one for apt and one for the Application Manager,
    which otherwise overwrites apt's. A comment right above a line becomes the
    name of the catalogue there.
    """
    lines, catalogues, name = [], [], None
    with open(path) as f:
        for number, line in enumerate(f, 1):
            line = line.strip()
            if not line.startswith("deb "):
                if line and not line.startswith("#"):
                    sys.exit(f"{path}:{number}: expected a line like "
                             "\"deb http://host/path/ dist components\"")
                name = line.lstrip("# ") or None
                continue
            line = line.split("#")[0].strip()
            words = line.split()
            if len(words) < 3 or (len(words) == 3) != words[2].endswith("/"):
                sys.exit(f"{path}:{number}: needs either a distribution and "
                         "components, or a directory that ends with a slash")
            lines.append(line + "\n")
            uri, dist, components = words[1], words[2], " ".join(words[3:])
            catalogues.append(
                f"  <catalogue>\n    <id>user-{len(lines)}</id>\n"
                f"    <name>{escape(name or uri)}</name>\n"
                f"    <uri>{escape(uri)}</uri>\n"
                f"    <dist>{escape(dist)}</dist>\n" +
                (f"    <components>{escape(components)}</components>\n"
                 if components else "") +
                f"    <enabled/>\n    <sort-weight>{100 - len(lines)}"
                "</sort-weight>\n  </catalogue>\n")
            name = None
    return {
        "/etc/apt/sources.list.d/hildon-application-manager.list":
            "".join(lines),
        "/usr/share/hildon-application-manager/catalogues/"
        "variant-catalogues.xexp":
            "<config>\n" + "".join(catalogues) + "</config>\n",
    }


def opt_files(cpio, here):
    """
    Everything in opt/ goes to /opt on the phone, see opt.c. Returns the list
    for it: directories with a slash in front, then their files.
    """
    listing = ""
    top = os.path.join(here, "opt")
    for path, directories, files in os.walk(top):
        directories.sort()
        relative = os.path.relpath(path, here)
        cpio.add(relative, 0o40755)
        if path != top:
            listing += f"/{relative[4:]} 755\n"
        for name in sorted(files):
            file = os.path.join(path, name)
            mode = os.stat(file).st_mode & 0o755
            with open(file, "rb") as f:
                cpio.add(f"{relative}/{name}", 0o100000 | mode, f.read())
            listing += f"{relative[4:]}/{name} {mode:o}\n".lstrip("/")
    return listing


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
            listing += f"{CONDITIONS.get(path, '')}/overlay/{name} {dest}\n"
        cpio.add("overlay/ld.so.preload", 0o100644,
                 b"/srv/libn900-devices.so\n")
        listing += "/overlay/ld.so.preload +/srv/ld.so.preload\n"
        sources = os.path.join(here, "sources.list")
        if os.path.exists(sources):
            for dest, text in package_sources(sources).items():
                name = os.path.basename(dest)
                cpio.add(f"overlay/{name}", 0o100644, text.encode())
                listing += f"/overlay/{name} {dest}\n"
        with open(os.path.join(here, "true"), "rb") as f:
            cpio.add("overlay/true", 0o100755, f.read())
        for dest in SKIP:
            listing += f"{CONDITIONS.get(dest, '')}/overlay/true {dest}\n"
        if os.path.isdir(os.path.join(here, "opt")):
            cpio.add("opt.list", 0o100644, opt_files(cpio, here).encode())
        cpio.add("overlay.list", 0o100644, listing.encode())
        cpio.add("TRAILER!!!", 0)


if __name__ == "__main__":
    main()
