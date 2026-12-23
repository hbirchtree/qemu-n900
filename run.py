#!/usr/bin/env python3
"""Start an emulated device as a settings file says.

    ./run.py                          with config.yml beside this script
    ./run.py --config FILE            with another one (or CONFIG=FILE)
    ./run.py -- -display gtk          with more options for QEMU
    ./run.py --print                  show the QEMU command instead

The settings file has the format of config.example.yml, with a
"board" naming the device: n900 (the default), i9300 (Samsung Galaxy S III)
or asusflo (Nexus 7, 2013). For the N900 this hands the file to run.sh, so it
starts exactly as before; see config.i9300.example.yml and
config.asusflo.example.yml for the others.

Android's disks are built once from the firmware named in the settings and
kept in images.changes, with what the device writes beside them in qcow2
files: delete the directory for a fresh device.
"""
import argparse
import os
import re
import shlex
import shutil
import signal
import socket
import json
import subprocess
import sys
import tempfile
import threading
import time
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
DRY_RUN = False                 # --print: build and create nothing
TOOLS = os.path.join(HERE, "tools")
# run.sh beside this starts the N900
MAEMO = HERE
# The QEMU that setup.sh builds, unless the settings name another
BUILT_QEMU = os.path.join(HERE, "qemu", "build", "qemu-system-arm")

# Nanoseconds per instruction, as powers of two, for QEMU's -icount
SPEEDS = {"full": None, 1000: "0", 500: "1", 250: "2", "exact": "1",
          "exact-1000": "0"}
EXACT = ("exact", "exact-1000")     # virtual time only (sleep=off)
# The GPU model of each board, whose "speed" property gpu_speed sets
GPUS = {"i9300": "mali400", "asusflo": "adreno320"}
BOARDS = ("n900", "i9300", "asusflo")

# Settings every board understands, and those of one board
COMMON = {
    "board": "n900", "qemu": "", "memory": None, "cpu_speed": "full",
    "images": {}, "kernel": {}, "root_shell": False, "qemu_options": [],
    "ethernet": False, "adb_key": "~/.android/adbkey.pub", "adb_port": 5590,
    "gpu_speed": "full",
}
IMAGES = {"changes": "", "sd": "", "emmc": ""}
KERNEL = {"image": "", "initrd": "", "dtb": "", "options": []}
BOARD_KEYS = {
    "i9300": {"android": {}, "board_revision": 12, "wifi": False},
    "asusflo": {"android": {}, "charger": "none", "usb_input": False,
                "build": ""},
}
ANDROID = {
    "i9300": {"boot": "", "system": "", "firmware": "", "bootloader": ""},
    "asusflo": {"boot": "", "factory": ""},
}


class SettingsError(Exception):
    pass


def take(settings, defaults, where=""):
    """Fill in defaults; a misspelt name should not be ignored silently"""
    if settings is None:
        settings = {}
    if not isinstance(settings, dict):
        raise SettingsError(f"{where or 'the file'} must consist of "
                            "'name: value' lines")
    for name in settings:
        if name not in defaults:
            raise SettingsError(f"unknown setting {where}{name}, expected "
                                f"one of: {', '.join(defaults)}")
    return {name: default if settings.get(name) is None else settings[name]
            for name, default in defaults.items()}


class Settings:
    def __init__(self, path):
        self.path = os.path.abspath(path)
        try:
            import yaml
        except ImportError:
            raise SettingsError("reading settings needs PyYAML "
                                "(Debian, Ubuntu: python3-yaml)")
        try:
            with open(self.path, encoding="utf-8") as f:
                raw = yaml.safe_load(f) or {}
        except (OSError, yaml.YAMLError) as e:
            raise SettingsError(str(e))
        if not isinstance(raw, dict):
            raise SettingsError("the file must consist of 'name: value' lines")
        self.raw = raw
        self.board = raw.get("board") or "n900"
        if self.board not in BOARDS:
            raise SettingsError(f"board must be one of: {', '.join(BOARDS)}")
        if self.board == "n900":
            if raw.get("cpu_speed") in EXACT or "gpu_speed" in raw:
                raise SettingsError("cpu_speed: exact, exact-1000 and "
                                    "gpu_speed are for the i9300 and "
                                    "asusflo")
            return                  # run.sh checks the rest
        s = take(raw, {**COMMON, **BOARD_KEYS[self.board]})
        self.s = s
        self.images = take(s["images"], IMAGES, "images.")
        self.kernel = take(s["kernel"], KERNEL, "kernel.")
        self.android = take(s["android"], ANDROID[self.board], "android.")
        if s["gpu_speed"] not in ("full", "device"):
            raise SettingsError("gpu_speed must be full or device")
        if s["cpu_speed"] not in SPEEDS:
            raise SettingsError("cpu_speed must be one of: " +
                                ", ".join(map(str, SPEEDS)))
        if s["memory"] is not None and (type(s["memory"]) is not int or
                                        not 256 <= s["memory"] <= 2048):
            raise SettingsError("memory must be a number from 256 to 2048")
        for name in ("qemu_options",):
            if not isinstance(s[name], list) or \
                    not all(isinstance(o, str) for o in s[name]):
                raise SettingsError(f"{name} must be a list like "
                                    '["-display", "none"]')
        if not isinstance(self.kernel["options"], list):
            raise SettingsError("kernel.options must be a list")
        for name in ("root_shell", "ethernet", "wifi"):
            if name in s and not isinstance(s[name], bool):
                raise SettingsError(f"{name} must be true or false")
        port = s["adb_port"]
        if type(port) is not int or not 1024 <= port <= 65535:
            raise SettingsError("adb_port must be a number from 1024 to 65535")

    def file(self, value, name, directory=False):
        """A path relative to the settings file, which has to exist"""
        if not value:
            return ""
        path = os.path.join(os.path.dirname(self.path),
                            os.path.expanduser(str(value)))
        if not (os.path.isdir if directory else os.path.isfile)(path):
            kind = "directory" if directory else "file"
            raise SettingsError(f"{name}: there is no {kind} {path}")
        return path

    def directory(self, value, name):
        path = os.path.join(os.path.dirname(self.path),
                            os.path.expanduser(str(value)))
        if not DRY_RUN:
            os.makedirs(path, exist_ok=True)
        return path


def adb_key(settings):
    """The host's public ADB key, which is only read; without one, no adb"""
    path = os.path.join(os.path.dirname(settings.path),
                        os.path.expanduser(str(settings.s["adb_key"] or "")))
    if settings.s["adb_key"] and os.path.isfile(path):
        return path
    log(f"no ADB key at {path}: starting without adb over TCP "
        "(adb keygen makes one)")
    return ""


def log(*args):
    print(*args, file=sys.stderr, flush=True)


def run(cmd, **kw):
    subprocess.run(cmd, check=True, **kw)


def qemu_img(*args):
    for candidate in (shutil.which("qemu-img"),):
        if candidate:
            return run([candidate, *args])
    raise SettingsError("qemu-img is needed for the disk overlays")


def overlay(base, changed):
    """What the device writes goes to a qcow2 file on top of the image"""
    if not DRY_RUN and not os.path.exists(changed):
        fmt = "qcow2" if open(base, "rb").read(4) == b"QFI\xfb" else "raw"
        qemu_img("create", "-q", "-f", "qcow2", "-b", os.path.abspath(base),
                 "-F", fmt, changed)
    return changed


def drive(file, **options):
    spec = "file=" + file.replace(",", ",,") + ",format=" + \
        ("qcow2" if file.endswith(".qcow2") else "raw")
    for k, v in options.items():
        spec += f",{k}={v}"
    return spec


def disks(settings, changes, kinds):
    """-drive options for images.sd and images.emmc, over qcow2 files in
    images.changes, or read-only (snapshot) without it"""
    args = []
    for name, index in kinds:
        image = settings.file(settings.images[name], f"images.{name}")
        if not image:
            continue
        if changes:
            image = overlay(image, os.path.join(changes, name + ".qcow2"))
            args += ["-drive", drive(image, **{"if": "sd", "index": index})]
        else:
            args += ["-drive", drive(image, **{"if": "sd", "index": index,
                                               "snapshot": "on"})]
    return args


def common_options(settings):
    s = settings.s
    args = []
    if s["memory"]:
        args += ["-m", str(s["memory"])]
    if s["cpu_speed"] in EXACT:
        # Virtual time only: what the guest measures is exact, but its clock
        # no longer follows the wall clock
        args += ["-icount", f"shift={SPEEDS[s['cpu_speed']]},sleep=off"]
    elif SPEEDS[s["cpu_speed"]] is not None:
        args += ["-icount", f"shift={SPEEDS[s['cpu_speed']]},align=on"]
    # Only when asked for: QEMU without the property still starts
    if s["gpu_speed"] != "full":
        args += ["-global", f"{GPUS[settings.board]}.speed={s['gpu_speed']}"]
    return args


def boot_image(path, out):
    """Kernel, ramdisk and command line of an Android boot image"""
    stamp = os.path.join(out, "info.txt")
    if DRY_RUN and not os.path.exists(stamp):
        return (os.path.join(out, "kernel"), os.path.join(out, "ramdisk"),
                "")
    if not os.path.exists(stamp) or \
            os.path.getmtime(stamp) < os.path.getmtime(path):
        run([sys.executable, "-I", os.path.join(TOOLS, "i9300",
                                                "unpackbootimg.py"),
             path, out], stdout=subprocess.DEVNULL)
    info = dict(line.rstrip("\n").split("=", 1)
                for line in open(stamp) if "=" in line)
    return (os.path.join(out, "kernel"), os.path.join(out, "ramdisk"),
            info.get("cmdline", ""))


def mainline(settings, machine, console):
    """A kernel of one's own, with its device tree"""
    k = settings.kernel
    kernel = settings.file(k["image"], "kernel.image")
    dtb = settings.file(k["dtb"], "kernel.dtb")
    if not dtb:
        raise SettingsError("kernel.image needs kernel.dtb, the device tree")
    changes = settings.images["changes"] and \
        settings.directory(settings.images["changes"], "images.changes")
    args = [*common_options(settings), "-M", machine, "-kernel", kernel,
            "-dtb", dtb,
            "-append", " ".join([f"console={console}", *k["options"]])]
    initrd = settings.file(k["initrd"], "kernel.initrd")
    if initrd:
        args += ["-initrd", initrd]
    return args, changes


# ---------------------------------------------------------------- i9300

def i9300_emmc(settings, changes):
    """eMMC with the phone's partitions: from a CM11 zip (android.system) or
    a Samsung firmware folder (android.firmware), built once"""
    a = settings.android
    tools = os.path.join(TOOLS, "i9300")
    base = os.path.join(changes, "emmc-android.img")
    source = a["system"] or a["firmware"]
    stamp = os.path.join(changes, "emmc-android.source")
    if DRY_RUN or (os.path.exists(base) and os.path.exists(stamp) and
                   open(stamp).read() == source):
        return base
    if os.path.exists(os.path.join(changes, "emmc.qcow2")):
        raise SettingsError(f"{changes} has the changes to another eMMC: "
                            "choose another images.changes for this firmware")
    work = tempfile.mkdtemp(prefix="i9300-build-", dir=changes)
    try:
        if a["system"]:
            log("building the eMMC from", a["system"], "(once)")
            zip_path = settings.file(a["system"], "android.system")
            with zipfile.ZipFile(zip_path) as z:
                for member in z.namelist():
                    if member.startswith(("system/", "META-INF/")) or \
                            member == "boot.img":
                        z.extract(member, work)
            run([sys.executable, "-I", os.path.join(tools, "mkandroid-emmc.py"),
                 "--system-dir", work, "--updater-script",
                 os.path.join(work, "META-INF/com/google/android/updater-script"),
                 "--out", base])
            shutil.copy(os.path.join(work, "boot.img"),
                        os.path.join(changes, "boot.img"))
        else:
            folder = settings.file(a["firmware"], "android.firmware", True)
            log("building the eMMC from", folder, "(once)")
            images = []
            for part, name in (("SYSTEM", "system.img"),
                               ("CACHE", "cache.img"),
                               ("HIDDEN", "hidden.img")):
                src = os.path.join(folder, name)
                if not os.path.exists(src):
                    continue
                raw = os.path.join(work, name + ".raw")
                run([sys.executable, "-I", os.path.join(tools, "simg2img.py"),
                     src, raw])
                images += ["--image", f"{part}={raw}"]
            run([sys.executable, "-I", os.path.join(tools, "mkandroid-emmc.py"),
                 *images, "--out", base])
            shutil.copy(os.path.join(folder, "boot.img"),
                        os.path.join(changes, "boot.img"))
            efs_normal_mode(base)
        with open(stamp, "w") as f:
            f.write(source)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return base


def efs_normal_mode(image):
    """Samsung's firmware runs its factory test mode when the EFS partition
    lacks FactoryApp/factorymode saying ON"""
    out = subprocess.run(["sfdisk", "-J", image], check=True,
                         capture_output=True, text=True).stdout
    part = [p for p in json.loads(out)["partitiontable"]["partitions"]
            if p.get("name") == "EFS"][0]
    with tempfile.TemporaryDirectory() as t:
        efs, on, label = (os.path.join(t, n) for n in ("efs", "on", "label"))
        run(["dd", f"if={image}", f"of={efs}", "bs=512",
             f"skip={part['start']}", f"count={part['size']}", "status=none"])
        open(on, "w").write("ON")
        open(label, "w").write("u:object_r:efs_file:s0\0")
        commands = "mkdir /FactoryApp\n"
        for name in ("factorymode", "keystr"):
            f = f"/FactoryApp/{name}"
            commands += (f"write {on} {f}\nset_inode_field {f} uid 1000\n"
                         f"set_inode_field {f} gid 1000\n"
                         f"set_inode_field {f} mode 0100644\n"
                         f"ea_set -f {label} {f} security.selinux\n")
        run(["debugfs", "-w", "-f", "-", efs], input=commands.encode(),
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        run(["dd", f"if={efs}", f"of={image}", "bs=512",
             f"seek={part['start']}", "conv=notrunc", "status=none"])


def bootloader_version(settings):
    """Samsung's boot loader names its firmware, which apps may ask for"""
    a = settings.android
    if a["bootloader"]:
        return a["bootloader"]
    if a["firmware"]:
        sboot = os.path.join(settings.file(a["firmware"], "android.firmware",
                                           True), "sboot.bin")
        if os.path.exists(sboot):
            found = re.search(rb"I9300[A-Z]{4}[0-9A-Z]{2}",
                              open(sboot, "rb").read())
            if found:
                return found.group().decode()
    return ""


def cpio_file(data, wanted):
    """A file's contents from a newc cpio archive, or None"""
    pos = 0
    while pos < len(data):
        f = [int(data[pos + 6 + 8 * i:pos + 14 + 8 * i], 16) for i in range(13)]
        namesize, filesize = f[11], f[6]
        name = data[pos + 110:pos + 110 + namesize - 1].decode()
        start = (pos + 110 + namesize + 3) & ~3
        if name == wanted:
            return data[start:start + filesize].decode()
        if name == "TRAILER!!!":
            return None
        pos = (start + filesize + 3) & ~3
    return None


def cpio_edit(data, files):
    """A newc cpio archive with @files (name: bytes) replaced or added"""
    files = dict(files)
    out = bytearray()
    pos = 0
    while pos < len(data):
        f = [int(data[pos + 6 + 8 * i:pos + 14 + 8 * i], 16) for i in range(13)]
        namesize, filesize = f[11], f[6]
        name = data[pos + 110:pos + 110 + namesize - 1].decode()
        start = (pos + 110 + namesize + 3) & ~3
        body = data[start:start + filesize]
        pos = (start + filesize + 3) & ~3
        if name == "TRAILER!!!":
            for new, content in files.items():
                out += cpio_entry(new, 0o100644, content)
            out += cpio_entry(name, 0, b"")
            break
        if name in files:
            f[6] = len(files[name])
            body = files.pop(name)
        out += b"070701" + b"".join(b"%08X" % v for v in f) + \
            name.encode() + b"\0"
        out += b"\0" * (-(110 + namesize) % 4) + body + b"\0" * (-len(body) % 4)
    return bytes(out)


def cpio_entry(name, mode, content):
    fields = [0, mode, 0, 0, 1, 0, len(content), 0, 0, 0, 0,
              len(name) + 1, 0]
    head = b"070701" + b"".join(b"%08X" % v for v in fields) + \
        name.encode() + b"\0"
    return head + b"\0" * (-len(head) % 4) + content + \
        b"\0" * (-len(content) % 4)


def android_ramdisk(ramdisk, out, root_shell=False, adb_key=None):
    """The emulator's copy of an Android ramdisk: with a root shell on the
    serial console, and/or with adbd on TCP port 5555 for this computer's
    ADB key (written as /adb_keys, which adbd reads beside its own list)"""
    import gzip
    data = gzip.open(ramdisk).read()
    prop = cpio_file(data, "default.prop")
    if prop is None:
        raise SettingsError("the boot image's ramdisk has no default.prop")
    files = {}
    if root_shell:
        for old, new in (("ro.secure=1", "ro.secure=0"),
                         ("ro.debuggable=0", "ro.debuggable=1"),
                         ("ro.adb.secure=1", "ro.adb.secure=0")):
            prop = prop.replace(old, new)
        # init's console service runs as the shell user: make it root
        rc = cpio_file(data, "init.rc")
        if rc:
            files["init.rc"] = re.sub(
                r"(service console [^\n]*\n(?:[ \t]+[^\n]*\n)*?)"
                r"[ \t]+user shell\n", r"\1", rc).encode()
    if adb_key:
        prop = re.sub(r"(?m)^persist\.sys\.usb\.config=.*\n?", "", prop)
        prop = prop.rstrip("\n") + "\npersist.sys.usb.config=mtp,adb\n" \
            "service.adb.tcp.port=5555\n"
        with open(adb_key, "rb") as f:
            files["adb_keys"] = f.read()
        # Keep the system from suspending (the screen still turns off), so
        # that adb over the network answers at once, as "Stay awake" would
        rc = files.get("init.rc") or (cpio_file(data, "init.rc") or "").encode()
        files["init.rc"] = rc + b"\n# adb over the network (emulator)\n" \
            b"on property:sys.boot_completed=1\n" \
            b"    write /sys/power/wake_lock qemu_adb_tcp\n"
    files["default.prop"] = prop.encode()
    with gzip.open(out, "wb") as f:
        f.write(cpio_edit(data, files))
    return out


def system_map(kernel):
    """System.map beside the kernel, for tools/i9300/android-logs.py: the
    kernel's symbols, from the kallsyms tables of its decompressed Image"""
    import zlib
    out = os.path.join(os.path.dirname(kernel), "System.map")
    if os.path.exists(out):
        return
    data = open(kernel, "rb").read()
    start = data.find(b"\x1f\x8b\x08")
    if start < 0:
        return
    try:
        image = zlib.decompressobj(16 + zlib.MAX_WBITS).decompress(data[start:])
    except zlib.error:
        return
    with tempfile.NamedTemporaryFile(dir=os.path.dirname(kernel)) as t:
        t.write(image)
        t.flush()
        with open(out + ".new", "w") as f:
            if subprocess.run([sys.executable, "-I", os.path.join(
                    TOOLS, "i9300", "kallsyms-extract.py"), t.name],
                    stdout=f, stderr=subprocess.DEVNULL).returncode == 0:
                os.replace(out + ".new", out)
            else:
                os.unlink(out + ".new")


def i9300(settings):
    s, a = settings.s, settings.android
    if s["ethernet"]:
        raise SettingsError("ethernet: the i9300 has no USB host port; "
                            "use wifi: true")
    machine = f"i9300,board-revision={int(s['board_revision'])}"
    # Wi-Fi: the access point "QEMU" leads to QEMU's user network; with an
    # ADB key, adbd listens on TCP and this computer's adb_port reaches it
    net = []
    key = ""
    if s["wifi"]:
        key = "" if settings.kernel["image"] else adb_key(settings)
        forward = f",hostfwd=tcp:127.0.0.1:{s['adb_port']}-:5555" if key \
            else ""
        net = ["-netdev", "user,id=wifi" + forward]
        machine += ",wifi-netdev=wifi"
    if settings.kernel["image"]:
        args, changes = mainline(settings, machine, "ttySAC2,115200")
        return args + net + disks(settings, changes, (("sd", 0), ("emmc", 1)))
    if not (a["system"] or a["firmware"]):
        raise SettingsError("the i9300 needs android.system (a CM11 zip), "
                            "android.firmware (a Samsung firmware folder) or "
                            "kernel.image")
    if a["system"] and a["firmware"]:
        raise SettingsError("android.system and android.firmware: choose one")
    if not settings.images["changes"]:
        raise SettingsError("Android needs images.changes, a directory for "
                            "its disk and what the phone writes")
    # before anything is created
    settings.file(a["system"], "android.system")
    settings.file(a["firmware"], "android.firmware", True)
    settings.file(a["boot"], "android.boot")
    changes = settings.directory(settings.images["changes"], "images.changes")
    base = i9300_emmc(settings, changes)
    boot = settings.file(a["boot"], "android.boot") or \
        os.path.join(changes, "boot.img")
    kernel, ramdisk, cmdline = boot_image(boot, os.path.join(changes, "boot"))
    if not DRY_RUN:
        system_map(kernel)
    if s["root_shell"] or key:
        copy = os.path.join(changes, "ramdisk-emulator")
        if key:
            log(f"adb over Wi-Fi: adb connect 127.0.0.1:{s['adb_port']} "
                "(once Wi-Fi is on and connected to QEMU)")
        ramdisk = copy if DRY_RUN else android_ramdisk(
            ramdisk, copy, s["root_shell"], key)
    options = [cmdline, "console=ttySAC2,115200"]
    if a["firmware"]:
        # What Samsung's boot loader passes; the framework needs the first
        options.append("androidboot.debug_level=0x4f4c")
        version = bootloader_version(settings)
        if version:
            options.append(f"androidboot.bootloader={version}")
    options += settings.kernel["options"]
    emmc = overlay(base, os.path.join(changes, "emmc.qcow2"))
    return [*common_options(settings), "-M", machine, "-kernel", kernel,
            "-initrd", ramdisk, "-append", " ".join(o for o in options if o),
            "-drive", drive(emmc, **{"if": "sd", "index": 1}),
            *net, *disks(settings, changes, (("sd", 0),))]


# -------------------------------------------------------------- asusflo

ASUSFLO_OPTIONS = ("console=ttyHSL0,115200,n8 androidboot.hardware=flo "
                   "user_debug=31 msm_rtb.filter=0x3F ehci-hcd.park=3")


def asusflo_emmc(settings, changes):
    a = settings.android
    tools = os.path.join(TOOLS, "asusflo")
    folder = settings.file(a["factory"], "android.factory", True)
    build = settings.s["build"]
    info = os.path.join(folder, "android-info.txt")
    if build and os.path.exists(info):
        loader = re.search(r"version-bootloader=FLO-([\d.]+)",
                           open(info).read())
        expected = {"jss15j": "03", "ktu84p": "04.02",
                    "mob30x": "04.08"}.get(build)
        if not expected:
            raise SettingsError("build must be jss15j, ktu84p or mob30x")
        if loader and not loader.group(1).startswith(expected):
            raise SettingsError(f"android.factory is not a {build} image")
    base = os.path.join(changes, "emmc-android.img")
    stamp = os.path.join(changes, "emmc-android.source")
    if DRY_RUN or (os.path.exists(base) and os.path.exists(stamp) and
                   open(stamp).read() == folder):
        return base
    if os.path.exists(os.path.join(changes, "emmc.qcow2")):
        raise SettingsError(f"{changes} has the changes to another eMMC: "
                            "choose another images.changes for this firmware")
    log("building the eMMC from", folder, "(once)")
    system = os.path.join(changes, "system.ext4")
    run([sys.executable, "-I", os.path.join(tools, "simg2img.py"),
         os.path.join(folder, "system.img"), system])
    if build == "mob30x":
        # Android 6 manages Ethernet only on devices with the feature: add
        # it to the emulator's copy of the system partition
        feature = os.path.join(changes, "android.hardware.ethernet.xml")
        context = os.path.join(changes, "system_file.context")
        with open(feature, "w") as f:
            f.write('<?xml version="1.0" encoding="utf-8"?>\n<permissions>\n'
                    '    <feature name="android.hardware.ethernet" />\n'
                    '</permissions>\n')
        with open(context, "wb") as f:
            f.write(b"u:object_r:system_file:s0\0")
        target = "/etc/permissions/android.hardware.ethernet.xml"
        for command in (f"write {feature} {target}",
                        f"ea_set -f {context} {target} security.selinux"):
            run(["debugfs", "-w", "-R", command, system],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        os.unlink(feature)
        os.unlink(context)
    run(["sh", os.path.join(tools, "mkandroid-emmc.sh"), system,
         os.path.join(folder, "boot.img"), base], stdout=subprocess.DEVNULL)
    os.unlink(system)
    shutil.copy(os.path.join(folder, "boot.img"),
                os.path.join(changes, "boot.img"))
    with open(stamp, "w") as f:
        f.write(folder)
    return base


def asusflo(settings):
    s, a = settings.s, settings.android
    machine = "asusflo"
    if s["charger"] == "qi":
        machine += ",wireless-charger=on"
    elif s["charger"] == "usb":
        machine += ",charger=on"
    elif s["charger"] != "none":
        raise SettingsError("charger must be one of: qi, usb, none")
    net = []
    key = ""
    if s["ethernet"]:
        key = "" if settings.kernel["image"] else adb_key(settings)
        forward = f",hostfwd=tcp:127.0.0.1:{s['adb_port']}-:5555" if key else ""
        # A globally administered address: Android's Ethernet ignores
        # locally administered ones
        net = ["-netdev", "user,id=eth" + forward, "-device",
               "usb-net,netdev=eth,mac=00:16:3e:00:00:01"]
    if s["usb_input"]:
        # QEMU puts a hub between them and the adapter on the OTG port; the
        # touchscreen is a single touch USB digitizer that Android takes
        # for a touchscreen (the tablet's own is not modelled)
        net += ["-device", "usb-kbd", "-device", "usb-touchscreen"]
    if settings.kernel["image"]:
        args, changes = mainline(settings, machine, "ttyMSM0,115200")
        return args + net + disks(settings, changes, (("emmc", 0),
                                                      ("sd", 1)))
    if not a["factory"]:
        raise SettingsError("the asusflo needs android.factory (the JSS15J "
                            "factory image folder) or kernel.image")
    if not settings.images["changes"]:
        raise SettingsError("Android needs images.changes, a directory for "
                            "its disk and what the tablet writes")
    settings.file(a["factory"], "android.factory", True)
    settings.file(a["boot"], "android.boot")
    changes = settings.directory(settings.images["changes"], "images.changes")
    base = asusflo_emmc(settings, changes)
    boot = settings.file(a["boot"], "android.boot") or \
        os.path.join(changes, "boot.img")
    kernel, ramdisk, _ = boot_image(boot, os.path.join(changes, "boot"))
    if s["ethernet"]:
        # The emulator's copy: DHCP for eth0 (Android 6's EthernetService
        # does its own), and adbd on TCP for this host
        eth = os.path.join(changes, "ramdisk-eth")
        options = [] if s["build"] == "mob30x" else ["--eth"]
        if key:
            options += ["--adb-key", key]
            log(f"adb over TCP: adb connect 127.0.0.1:{s['adb_port']}")
        if not DRY_RUN:
            run([sys.executable, "-I", os.path.join(TOOLS, "asusflo",
                                                    "mkramdisk.py"),
                 *options, ramdisk, eth], stdout=subprocess.DEVNULL)
        ramdisk = eth
    emmc = overlay(base, os.path.join(changes, "emmc.qcow2"))
    # MOB30X's boot image asks for more vmalloc space (its KGSL)
    options = [ASUSFLO_OPTIONS] + (["vmalloc=340M"] if s["build"] == "mob30x"
                                   else [])
    return [*common_options(settings), "-M", machine, "-kernel", kernel,
            "-initrd", ramdisk,
            "-append", " ".join([*options, *settings.kernel["options"]]),
            "-drive", drive(emmc, **{"if": "sd", "index": 0}), *net]


# ---------------------------------------------------------------- n900

PATH_KEYS = {"images": ("flash", "emmc", "sd", "changes"),
             "kernel": ("image", "initrd"), "share": ("directory",)}


def n900(settings, extra, show):
    """maemo-qemu's run.sh, with the file minus "board" and with paths that
    do not depend on where the copy lies"""
    import yaml
    raw = dict(settings.raw)
    raw.pop("board", None)
    base = os.path.dirname(settings.path)
    for section, keys in PATH_KEYS.items():
        values = raw.get(section)
        if isinstance(values, dict):
            for key in keys:
                if isinstance(values.get(key), str) and values[key]:
                    values[key] = os.path.join(base,
                                               os.path.expanduser(values[key]))
    ssh = raw.get("ssh")
    if isinstance(ssh, dict) and ssh.get("keys"):
        keys = ssh["keys"] if isinstance(ssh["keys"], list) else [ssh["keys"]]
        ssh["keys"] = [os.path.join(base, os.path.expanduser(str(k)))
                       for k in keys]
    command = [os.path.join(MAEMO, "run.sh"), *extra]
    if show:
        print(shlex.join(command))
        return 0
    with tempfile.NamedTemporaryFile("w", suffix=".yml", delete=False) as f:
        yaml.safe_dump(raw, f)
    try:
        return wait(subprocess.Popen(command, env={**os.environ,
                                                   "CONFIG": f.name}))
    finally:
        os.unlink(f.name)


def wait(process):
    """Pass on Ctrl+C and termination, and wait for QEMU"""
    for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
        signal.signal(sig, lambda n, _: process.send_signal(n))
    return process.wait()


def plug_otg_later(qmp_path, delay):
    """Linux 3.4 on the asusflo switches to USB host mode on the edge of the
    OTG cable's ID pin, so the cable goes in once the kernel is up"""
    def work():
        time.sleep(delay)
        try:
            s = socket.socket(socket.AF_UNIX)
            s.connect(qmp_path)
            f = s.makefile("rw")
            f.readline()
            for command in ({"execute": "qmp_capabilities"},
                            {"execute": "qom-set", "arguments": {
                                "path": "/machine", "property": "otg-cable",
                                "value": True}}):
                f.write(json.dumps(command) + "\n")
                f.flush()
                f.readline()
            log("OTG cable with the Ethernet adapter plugged in")
            s.close()
        except OSError as e:
            log("could not plug the OTG cable in:", e)
    threading.Thread(target=work, daemon=True).start()


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    parser.add_argument("--config", metavar="FILE",
                        default=os.environ.get("CONFIG") or
                        os.path.join(HERE, "config.yml"))
    parser.add_argument("--print", action="store_true", dest="show",
                        help="print the QEMU command instead of running it")
    parser.add_argument("qemu_args", nargs="*", metavar="qemu",
                        help="more options for QEMU")
    args = parser.parse_args()
    global DRY_RUN
    DRY_RUN = args.show
    try:
        settings = Settings(args.config)
        if settings.board == "n900":
            return n900(settings, args.qemu_args, args.show)
        build = {"i9300": i9300, "asusflo": asusflo}[settings.board]
        qemu = settings.s["qemu"] or (BUILT_QEMU if os.path.exists(
            BUILT_QEMU) else "qemu-system-arm")
        qemu = settings.file(qemu, "qemu") if os.sep in str(qemu) else \
            shutil.which(qemu) or qemu
        command = [qemu, *build(settings), *settings.s["qemu_options"],
                   *args.qemu_args]
    except (SettingsError, subprocess.CalledProcessError) as e:
        sys.exit(f"{args.config}: {e}")
    folder = session_folder(settings)
    command += session_options(folder, command)
    if args.show:
        print(shlex.join(command))
        return 0
    log(f"session: {folder} (qmp.sock, monitor.sock, console.sock, "
        "console.log)")
    if settings.board == "asusflo" and settings.s["ethernet"] and \
            not settings.kernel["image"]:
        # Android 4.3's system server dies (CaptivePortalTracker: "Cannot
        # broadcast before boot completed") when Ethernet comes up before
        # the boot completes: plug the adapter in after it on JSS15J
        plug_otg_later(os.path.join(folder, "qmp.sock"),
                       60 if settings.s["build"] in ("ktu84p", "mob30x")
                       else 240)
    return wait(subprocess.Popen(command))


def session_folder(settings):
    """Where a run keeps its control sockets and console log: "session" in
    images.changes, or a new temporary directory"""
    changes = settings.images.get("changes")
    folder = None
    if changes:
        folder = os.path.join(settings.directory(changes, "images.changes")
                              if not DRY_RUN else
                              os.path.expanduser(str(changes)), "session")
    # Unix socket paths are limited to 107 bytes
    if not folder or len(os.path.join(folder, "monitor.sock")) > 100:
        folder = tempfile.mkdtemp(prefix="qemu-session-") if not DRY_RUN \
            else os.path.join(tempfile.gettempdir(), "qemu-session-XXXX")
    if not DRY_RUN:
        os.makedirs(folder, exist_ok=True)
        for name in ("qmp.sock", "monitor.sock", "console.sock"):
            try:
                os.unlink(os.path.join(folder, name))
            except FileNotFoundError:
                pass
        log_path = os.path.join(folder, "console.log")
        if os.path.exists(log_path):
            os.replace(log_path, log_path + ".1")
    return folder


def session_options(folder, command):
    """A second way in that leaves the viewer's own QMP alone: QMP and
    monitor sockets, and the first serial port (the console) on a socket
    whose output always goes to console.log, read or not"""
    options = [
        "-qmp", f"unix:{os.path.join(folder, 'qmp.sock')},server=on,wait=off",
        "-monitor",
        f"unix:{os.path.join(folder, 'monitor.sock')},server=on,wait=off"]
    if "-serial" not in command:
        options += [
            "-chardev", "socket,id=console,server=on,wait=off,path=" +
            os.path.join(folder, "console.sock") + ",logfile=" +
            os.path.join(folder, "console.log"),
            "-serial", "chardev:console"]
    return options


if __name__ == "__main__":
    sys.exit(main())
