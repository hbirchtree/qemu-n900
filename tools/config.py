#!/usr/bin/env python3
"""Check a config.yml and print it as variable assignments for run.sh."""

import os
import shlex
import sys

# Nanoseconds per instruction, as powers of two, for QEMU's -icount
SPEEDS = {"full": "", 1000: "0", 500: "1", 250: "2"}
GPU_SPEEDS = ("full", "beaglebone")


def fail(message):
    sys.exit(f"{sys.argv[1]}: {message}")


def flag(value, name):
    if not isinstance(value, bool):
        fail(f"{name} must be true or false")
    return "1" if value else ""


def take(settings, defaults, where=""):
    """Fill in defaults; a misspelt name should not be ignored silently"""
    if not isinstance(settings, dict):
        fail(f"{where or 'the file'} must consist of 'name: value' lines")
    for name in settings:
        if name not in defaults:
            fail(f"unknown setting {where}{name}, "
                 f"expected one of: {', '.join(defaults)}")
    return {name: default if settings.get(name) is None else settings[name]
            for name, default in defaults.items()}


def read_keys(files):
    """Contents of files with public keys, for the phone's authorized_keys"""
    if isinstance(files, str):
        files = [files]
    if not isinstance(files, list) or \
            not all(isinstance(f, str) for f in files):
        fail("ssh.keys must be a file or a list like [~/.ssh/id_ed25519.pub]")
    keys = []
    for name in files:
        try:
            with open(beside_config(name), encoding="utf-8") as f:
                lines = [line.strip() for line in f]
        except (OSError, UnicodeDecodeError) as e:
            fail(f"ssh.keys: {name}: {e}")
        if any("PRIVATE KEY" in line for line in lines):
            fail(f"ssh.keys: {name} is a private key, use {name}.pub")
        found = [line for line in lines if line and line[0] != "#"]
        if not found:
            fail(f"ssh.keys: no key in {name}")
        keys += found
    return "\n".join(keys)


def kernel_options(options):
    if not isinstance(options, list) or \
            not all(isinstance(o, str) for o in options):
        fail("kernel.options must be a list like [quiet, printk.time=1]")
    for option in options:
        if len(option.split()) != 1:
            fail(f'kernel.options: "{option}" must be one option, without '
                 "spaces")
        if option.startswith(("mem=", "vmalloc=")):
            fail(f"kernel.options: {option}: use the setting memory instead")
    return " ".join(options)


def find_file(path, name):
    path = path and beside_config(str(path))
    if path and not os.path.isfile(path):
        fail(f"{name}: there is no file {path}")
    return path


def beside_config(path):
    """Relative to the file, wherever run.sh is started from"""
    return os.path.join(os.path.dirname(os.path.abspath(sys.argv[1])),
                        os.path.expanduser(path))


def main():
    try:
        import yaml
    except ImportError:
        fail("reading this needs PyYAML (Debian, Ubuntu: python3-yaml)")
    try:
        with open(sys.argv[1], encoding="utf-8") as f:
            settings = yaml.safe_load(f)
    except (OSError, yaml.YAMLError) as e:
        fail(e)

    board = settings.get("board") if isinstance(settings, dict) else None
    if board not in (None, "n900"):
        fail(f"board {board} is started by ./run.py --config FILE")
    s = take(settings or {}, {
        "board": "n900", "memory": 256, "cpu_speed": "full", "images": {},
        "kernel": {}, "real_drivers": {}, "share": {}, "root_shell": False,
        "ssh": {}, "qemu_options": []})
    images = take(s["images"], {"flash": "", "emmc": "", "sd": "",
                                "changes": ""}, "images.")
    kernel = take(s["kernel"], {"image": "", "initrd": "", "options": []},
                  "kernel.")
    real = take(s["real_drivers"],
                {"gpu": False, "gpu_speed": "full", "wifi": False},
                "real_drivers.")
    share = take(s["share"], {"directory": "", "read_only": False}, "share.")
    ssh = take(s["ssh"], {"port": "", "keys": []}, "ssh.")

    most = 1024 if kernel["image"] else 352
    if type(s["memory"]) is not int or not 256 <= s["memory"] <= most:
        fail(f"memory must be a number from 256 to {most}")
    if s["cpu_speed"] not in SPEEDS:
        fail(f"cpu_speed must be one of: {', '.join(map(str, SPEEDS))}")
    if real["gpu_speed"] not in GPU_SPEEDS:
        fail("real_drivers.gpu_speed must be one of: " + ", ".join(GPU_SPEEDS))
    port = ssh["port"]
    if port != "" and (type(port) is not int or not 1024 <= port <= 65535):
        fail("ssh.port must be a number from 1024 to 65535")
    options = s["qemu_options"]
    if not isinstance(options, list) or \
            not all(isinstance(o, (str, int)) for o in options):
        fail('qemu_options must be a list like ["-display", "none"]')
    directory = str(share["directory"])
    if directory:
        directory = beside_config(directory)

    no_initrd = kernel["initrd"] is False
    for section, where, files in (images, "images", ("flash", "emmc", "sd")), \
            (kernel, "kernel", ("image", "initrd")):
        for name in files:
            section[name] = find_file(section[name], f"{where}.{name}")
    changes = images["changes"] and beside_config(str(images["changes"]))

    for name, value in {
        "memory": s["memory"],
        "icount_shift": SPEEDS[s["cpu_speed"]],
        "flash": images["flash"],
        "emmc": images["emmc"],
        "sd": images["sd"],
        "changes": changes,
        "kernel": kernel["image"],
        "initrd": "none" if no_initrd else kernel["initrd"],
        "kernel_options": kernel_options(kernel["options"]),
        "real_gpu": flag(real["gpu"], "real_drivers.gpu"),
        "real_wifi": flag(real["wifi"], "real_drivers.wifi"),
        "gpu_speed": "" if real["gpu_speed"] == "full" else real["gpu_speed"],
        "share": directory,
        "share_read_only": flag(share["read_only"], "share.read_only"),
        "root_shell": flag(s["root_shell"], "root_shell"),
        "ssh_port": port,
        "ssh_keys": read_keys(ssh["keys"]),
        "options": shlex.join(str(o) for o in options),
    }.items():
        print(f"config_{name}={shlex.quote(str(value))}")


if __name__ == "__main__":
    main()
