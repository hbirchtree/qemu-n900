#!/usr/bin/env python3
"""Prepare NITDroid, Android 2.3.7 for the N900, for the emulator.

The directory ARCHIVE must have N12_UMay.tar.bz2, N12_update_2.3.7.tar.bz2 and
nitdroid-kernel-2.6.28-07*.deb. They are only read. The result is a kernel, an
initramfs and an eMMC image. Start them with

    CONFIG=config.android.example.yml ./run.sh

If the eMMC image already exists, it stays as it is. Run this again after
changes to guest/ to get a new initramfs.

Needs fakeroot and dpkg-deb, and what tools/mkemmc.py needs.
"""
import argparse
import glob
import hashlib
import hmac
import os
import re
import shutil
import ssl
import struct
import subprocess
import sys
import tempfile

PROJECT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(PROJECT, "guest"))
from mkinitramfs import Cpio  # noqa: E402

ARCHIVES = ["N12_UMay.tar.bz2", "N12_update_2.3.7.tar.bz2",
            "nitdroid-kernel-2.6.28-07*.deb"]

# For the partition with Android, before the modules that NITDroid asks for
STORAGE = ["mmc_core", "mmc_block", "omap_hsmmc", "ext3"]
# For the rules of iptables in guest/android_https.c
FIREWALL = ["iptable_nat", "nf_conntrack_ipv4", "ipt_REDIRECT", "xt_tcpudp"]
# Drivers of the GPU, which is not emulated
NO_MODULES = ["pvrsrvkm", "omaplfb"]

# Our own, from guest/
COVER = ["libGLES_n900.so", "android_net.ko", "wpa_supplicant"]
# Runs when Wi-Fi is turned on; the real one prepares the chip
WIFI_LOADER = b"#!/system/bin/sh\nsetprop wlan.driver.status ok\n"


def run(*cmd):
    subprocess.run(cmd, check=True)


def write(path, text):
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


def find(directory, pattern):
    found = glob.glob(os.path.join(glob.escape(directory), pattern))
    if len(found) != 1:
        sys.exit(f"{directory} must have one file {pattern}, "
                 f"but has {len(found)}")
    return found[0]


def module_list(directory):
    """
    Names and parameters of the modules to load, each after the ones it needs.
    """
    modules = []

    def add(name, parameters=""):
        for name in (name, name.replace("-", "_"), name.replace("_", "-")):
            path = os.path.join(directory, name + ".ko")
            if os.path.exists(path):
                break
        else:
            return              # part of the kernel
        if name in (m[0] for m in modules):
            return
        with open(path, "rb") as f:
            needs = re.search(rb"\0depends=([^\0]*)\0", f.read())
        for needed in needs[1].decode().split(",") if needs else []:
            if needed:
                add(needed)
        modules.append((name, parameters))

    for name in STORAGE:
        add(name)
    with open(os.path.join(directory, "modules.boot")) as f:
        for line in f:
            name, _, parameters = line.split("#")[0].strip().partition(" ")
            if name and name not in NO_MODULES:
                add(name, parameters.strip())
    for name in FIREWALL:
        add(name)
    return modules


def store_checksum(store, password="changeit"):
    """
    Checksum of a key store of Bouncy Castle without the one at its end. The
    key for it is made from the password as in PKCS #12, appendix B.
    """
    version, salt_length = struct.unpack(">II", store[:8])
    salt = store[8:8 + salt_length]
    iterations = struct.unpack(">I", store[8 + salt_length:][:4])[0]
    text = (password + "\0").encode("utf-16-be")

    def fill(data):
        size = -(-len(data) // 64) * 64
        return (data * (size // len(data) + 1))[:size]

    key = b"\3" * 64 + fill(salt) + fill(text)
    for _ in range(iterations):
        key = hashlib.sha1(key).digest()
    if version == 1:
        key = key[:2]           # a bug of that version
    entries = store[12 + salt_length:]
    return hmac.new(key, entries, hashlib.sha1).digest()


def add_authority(store, certificate):
    """
    Add a certificate to a key store in the format of Bouncy Castle, which is
    its version, salt, number of iterations, entries, a zero and a checksum.
    """
    name, kind = b"n900-emulator", b"X.509"
    entry = (b"\1" + struct.pack(">H", len(name)) + name +
             struct.pack(">QI", 0, 0) +         # date, length of a chain
             struct.pack(">H", len(kind)) + kind +
             struct.pack(">I", len(certificate)) + certificate)
    salt_length = struct.unpack(">I", store[4:8])[0]
    entries = 12 + salt_length
    if store_checksum(store[:-20]) != store[-20:]:
        sys.exit("cacerts.bks: the format or password is not as expected")
    store = store[:entries] + entry + store[entries:-20]
    return store + store_checksum(store)


def make_initramfs(path, module_directory, authorities):
    with open(path, "wb") as out:
        cpio = Cpio(out)
        for d in ("dev", "root", "sys", "lib", "cover", "stage"):
            cpio.add(d, 0o40755)
        cpio.add("dev/console", 0o20600, rdev=(5, 1))
        cpio.add("dev/mmcblk0p2", 0o60600, rdev=(179, 2))
        with open(os.path.join(PROJECT, "guest", "nitdroid"), "rb") as f:
            cpio.add("init", 0o100755, f.read())
        # In place of Android's, see nitdroid.c
        cpio.add("cover/egl.cfg", 0o100644, b"0 0 android\n0 1 n900\n")
        cpio.add("cover/wifi", 0o100755, WIFI_LOADER)
        with open(os.path.join(PROJECT, "https", "ca.pem")) as f:
            ca = ssl.PEM_cert_to_DER_cert(f.read())
        cpio.add("cover/cacerts.bks", 0o100644, add_authority(authorities, ca))
        for name in COVER:
            with open(os.path.join(PROJECT, "guest", name), "rb") as f:
                cpio.add(f"cover/{name}", 0o100755, f.read())
        listing = ""
        for name, parameters in module_list(module_directory):
            with open(os.path.join(module_directory, name + ".ko"), "rb") as f:
                cpio.add(f"lib/{name}.ko", 0o100644, f.read())
            listing += f"/lib/{name}.ko {parameters}\n"
        cpio.add("modules", 0o100644, listing.encode())
        cpio.add("TRAILER!!!", 0)


def make_emmc(path, tmp, archives, modules):
    root = os.path.join(tmp, "root")
    os.mkdir(root)
    for archive in archives:
        run("tar", "-xjf", archive, "-C", root, "--numeric-owner",
            "--same-owner")

    installed = os.path.join(root, "system/lib/modules",
                             os.path.basename(modules))
    shutil.rmtree(installed, ignore_errors=True)
    shutil.copytree(modules, installed)
    run("chown", "-R", "0:0", installed)

    # Parts of the real GPU's driver; Android has its own gralloc
    os.unlink(os.path.join(root, "system/lib/hw/gralloc.omap3.so"))
    write(os.path.join(root, "system/bin/sgx/rc.pvr"),
          "#!/system/bin/sh\nexit 0\n")

    run(sys.executable, os.path.join(PROJECT, "tools", "mkemmc.py"),
        "--home", root, path + ".part")
    os.rename(path + ".part", path)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    ap.add_argument("archive", metavar="ARCHIVE")
    ap.add_argument("output", nargs="?", metavar="OUTPUT",
                    default=os.path.join(PROJECT, "images", "nitdroid"),
                    help="directory for the result (images/nitdroid)")
    args = ap.parse_args()

    system, update, kernel = (find(args.archive, a) for a in ARCHIVES)
    emmc = os.path.join(args.output, "emmc.img")
    if not os.path.exists(emmc) and os.geteuid():
        # Android's files belong to many users
        os.execvp("fakeroot", ["fakeroot", sys.executable, *sys.argv])

    run("make", "-s", "-C", os.path.join(PROJECT, "guest"), "nitdroid",
        *COVER, "../https/ca.pem")
    os.makedirs(args.output, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.output) as tmp:
        package = os.path.join(tmp, "kernel")
        run("dpkg-deb", "-x", kernel, package)
        shutil.copy(find(os.path.join(package, "boot", "multiboot"),
                         "vmlinuz*"), os.path.join(args.output, "vmlinuz"))
        modules = find(os.path.join(package, "and/system/lib/modules"), "*")
        authorities = subprocess.run(
            ["tar", "-xjOf", update, "system/etc/security/cacerts.bks"],
            check=True, stdout=subprocess.PIPE).stdout
        make_initramfs(os.path.join(args.output, "initramfs.cpio"), modules,
                       authorities)
        if not os.path.exists(emmc):
            make_emmc(emmc, tmp, [system, update], modules)
    print("Ready: CONFIG=config.android.example.yml ./run.sh")


if __name__ == "__main__":
    main()
