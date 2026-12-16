#!/usr/bin/env python3
"""Check a config.yml and print it as variable assignments for run.sh."""

import os
import shlex
import sys

# Nanoseconds per instruction, as powers of two, for QEMU's -icount
SPEEDS = {"full": "", 1000: "0", 500: "1", 250: "2"}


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

    s = take(settings or {}, {
        "memory": 256, "cpu_speed": "full", "share": {}, "root_shell": False,
        "ssh_port": "", "qemu_options": []})
    share = take(s["share"], {"directory": "", "read_only": False}, "share.")

    if type(s["memory"]) is not int or not 256 <= s["memory"] <= 352:
        fail("memory must be a number from 256 to 352")
    if s["cpu_speed"] not in SPEEDS:
        fail(f"cpu_speed must be one of: {', '.join(map(str, SPEEDS))}")
    port = s["ssh_port"]
    if port != "" and (type(port) is not int or not 1024 <= port <= 65535):
        fail("ssh_port must be a number from 1024 to 65535")
    options = s["qemu_options"]
    if not isinstance(options, list) or \
            not all(isinstance(o, (str, int)) for o in options):
        fail('qemu_options must be a list like ["-display", "none"]')
    directory = os.path.expanduser(str(share["directory"]))
    if directory:
        # Relative to the file, wherever run.sh is started from
        directory = os.path.join(
            os.path.dirname(os.path.abspath(sys.argv[1])), directory)

    for name, value in {
        "memory": s["memory"],
        "icount_shift": SPEEDS[s["cpu_speed"]],
        "share": directory,
        "share_read_only": flag(share["read_only"], "share.read_only"),
        "root_shell": flag(s["root_shell"], "root_shell"),
        "ssh_port": port,
        "options": shlex.join(str(o) for o in options),
    }.items():
        print(f"config_{name}={shlex.quote(str(value))}")


if __name__ == "__main__":
    main()
