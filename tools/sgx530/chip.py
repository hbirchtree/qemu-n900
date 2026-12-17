#!/usr/bin/env python3
"""Compare the emulated SGX530's shader instructions with those of a real one.

HOST is a computer with that GPU for ssh, such as a BeagleBone Black with TI's
driver, and gcc. Everything goes to /tmp/sgx530 there. QEMU must have been
built in qemu/. The results are random programs that give different bits, as
"instruction, inputs, real, emulated".

See docs/sgx530.md for what has been found this way. To try something else,
import this file: run() and emulate() take lists of instructions.
"""
import argparse
import os
import random
import shlex
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
QEMU = os.path.join(os.path.dirname(os.path.dirname(HERE)), "qemu")
EMULATED = os.path.join(QEMU, "build", "sgx530-emulated")
DIRECTORY = "/tmp/sgx530"


# Instructions: the second word is in the upper half

def bits(value):
    return struct.unpack("<I", struct.pack("<f", value))[0]


def number(value):
    return struct.unpack("<f", struct.pack("<I", value))[0]


def half(value):
    return struct.unpack("<H", struct.pack("<e", value))[0]


def limm(register, value):
    """Load 32 bits into a temporary register"""
    return ((0xfca00000 | (value >> 21 & 31) << 4 | value >> 26 << 12) << 32 |
            register << 21 | value & 0x1fffff)


def to_internal(internal, register):
    return 0x28881003 << 32 | internal << 21 | register << 7


def output(register):
    """Show a temporary register; must come last"""
    return 0x28851001 << 32 | register << 7


def output_internal(internal):
    return 0x28871001 << 32 | 3 << 30 | internal << 7


def operation(upper, lower=0, target=3, sources=(10, 11, 12)):
    return (upper << 32 | lower | target << 21 | sources[0] << 14 |
            sources[1] << 7 | sources[2])


# Running them

def prepare(host, device):
    """Build both sides"""
    flags = subprocess.run(["pkg-config", "--cflags", "--libs", "glib-2.0"],
                           check=True, capture_output=True, text=True).stdout
    subprocess.run(["gcc", "-O1", "-w", "-o", EMULATED,
                    os.path.join(HERE, "emulated.c"),
                    os.path.join(QEMU, "hw/arm/sgx530_usse.c"),
                    "-I" + os.path.join(QEMU, "build"),
                    "-I" + os.path.join(QEMU, "include"),
                    "-I" + os.path.join(QEMU, "hw/arm"),
                    *shlex.split(flags), "-lm"], check=True)
    with open(os.path.join(HERE, "on_chip.c"), "rb") as f:
        subprocess.run(
            ["ssh", host, f"mkdir -p {DIRECTORY} && cd {DIRECTORY} && "
             "cat > on_chip.c && gcc -O1 -o on_chip on_chip.c -L/usr/lib "
             "-l:libGLESv2.so.2 -l:libEGL.so.1 -l:libgbm.so.2 "
             "-Wl,-rpath,/usr/lib"],
            stdin=f, stderr=subprocess.DEVNULL, check=True)
    run.command = ["ssh", host, f"{DIRECTORY}/on_chip {shlex.quote(device)}"]


def answers(command, programs):
    text = "\n".join(" ".join(f"{i:016x}" for i in p) for p in programs)
    for _ in range(3):      # TI's driver sometimes fails to start
        done = subprocess.run(command, input=text + "\n", text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        if not done.returncode:
            break
    else:
        sys.exit(f"{command[0]}: {done.stderr}")
    result = done.stdout
    # The login or the driver may have something to say, too
    lines = [line for line in result.split("\n") if len(line) == 8 and
             all(c in "0123456789abcdef" for c in line)]
    if len(lines) != len(programs):
        sys.exit(f"{command[0]}: {len(lines)} answers to {len(programs)} "
                 "programs")
    return [int(line, 16) for line in lines]


def run(programs):
    return answers(run.command, programs)


def emulate(programs):
    return answers([EMULATED], programs)


# Random programs: each function makes one, and what to print about it

def some_bits(*numbers):
    return sum(random.randrange(2) << n for n in numbers)


def some_float():
    return bits(random.choice((random.uniform(-4, 4), random.uniform(0, 1),
                               random.uniform(-300, 300),
                               random.choice((0, 1, -1, .5, 2)))))


def some_halves():
    return struct.unpack("<I", struct.pack("<ee", *(
        random.choice((random.uniform(-4, 4), random.uniform(0, 1),
                       random.choice((0, 1, -1, .5, 2)))) for _ in "12")))[0]


def some_program(value, upper, lower=0):
    values = [value() for _ in range(3)]
    return ([limm(10 + i, v) for i, v in enumerate(values)] +
            [limm(3, 0x11111111), operation(upper, lower), output(3)], values)


def test_fmad():        # fmad, fadm, fmsa, fsubflr
    return some_program(some_float,
                        0x00801000 | some_bits(3, 4, 5, 6, 7, 8, 9, 10))


def test_scalar():      # frcp, frsq, flog2, fexp2
    return some_program(some_float, 0x08801000 | some_bits(5, 6, 9, 10))


def test_minmax():
    return some_program(some_float, 0x18801000 |
                        some_bits(3, 4, 5, 6, 7, 8, 9))


def test_fmad16():
    return some_program(some_halves, 0x30801000 | some_bits(3, 4, 5, 6, 7, 8))


def test_efo():
    program, values = some_program(some_float, 0x38800000 | some_bits(
        3, 4, 5, 6, 7, 8, 9, 10, 14, 15, 16, 17, 18, 19, 20, 21, 22))
    internal = [some_float(), some_float()]
    start = [limm(13, internal[0]), limm(14, internal[1]), to_internal(0, 13),
             to_internal(1, 14)]
    last = random.choice((output(3), output_internal(0), output_internal(1)))
    return start + program[:-1] + [last], values + internal


def test_pack():        # the pairs that compilers use
    u8, u16, s16, f16, f32, c10 = 0, 3, 4, 5, 6, 7
    source, target = random.choice((
        (f32, u8), (f16, u8), (u8, f16), (u8, f32), (f32, f16), (f16, f32),
        (u8, u8), (f32, s16), (f32, u16), (s16, f32), (u16, f32), (f16, f16),
        (f32, f32), (f32, c10), (f16, c10), (c10, f16), (c10, f32), (c10, u8),
        (c10, c10)))
    mask = random.choice({u8: (15, 3, 12, 6, 9), c10: (15, 3, 12, 6, 9),
                          f32: (15,)}.get(target, (15, 3, 12)))
    lanes = {u8: (0, 1, 2, 3), c10: (0, 1, 2, 3), f32: (0,)}.get(source,
                                                                (0, 2))
    value = {f32: some_float, f16: some_halves}.get(
        source, lambda: random.getrandbits(32))
    values = [value(), value()]
    lower = (random.randrange(2) << 18 | random.choice(lanes) << 16 |
             random.choice(lanes) << 14)
    return [limm(10, values[0]), limm(11, values[1]), limm(3, 0x11111111),
            operation(0x40801000 | source << 9 | target << 6 | mask << 2,
                      lower, sources=(0, 10, 11)), output(3)], values


def test_blend():       # sop2, without its rarest factors
    upper = (0x80800000 | random.randrange(6) << 6 | random.randrange(6) << 3 |
             random.randrange(3) << 20 | random.randrange(3) << 9 |
             some_bits(2, 11, 15, 24))
    values = [random.getrandbits(32), random.getrandbits(32)]
    return [limm(11, values[0]), limm(12, values[1]), limm(3, 0x11111111),
            operation(upper, some_bits(14, 15, 16, 17, 18, 19, 20),
                      sources=(0, 11, 12)), output(3)], values


TESTS = {name[5:]: f for name, f in globals().items()
         if name.startswith("test_")}


def distance(a, b):
    """In units of the last place, for floats"""
    if (a ^ b) >> 31:
        return abs((a & 0x7fffffff) + (b & 0x7fffffff))
    return abs(a - b)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    ap.add_argument("host", metavar="HOST")
    ap.add_argument("tests", nargs="*", metavar="TEST",
                    help="some of " + ", ".join(TESTS))
    ap.add_argument("--device", default="/dev/dri/card1",
                    help="of the GPU (/dev/dri/card1)")
    ap.add_argument("--count", type=int, default=1000)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--show", type=int, default=5, help="differences")
    args = ap.parse_args()
    unknown = set(args.tests) - set(TESTS)
    if unknown:
        ap.error("no test " + ", ".join(sorted(unknown)))

    prepare(args.host, args.device)
    for name in args.tests or TESTS:
        random.seed(args.seed)
        cases = [TESTS[name]() for _ in range(args.count)]
        programs = [program for program, _ in cases]
        real, emulated = run(programs), emulate(programs)
        different = [(program, values, a, b)
                     for (program, values), a, b in zip(cases, real, emulated)
                     if a != b]
        far = [d for d in different if distance(d[2], d[3]) > 2]
        print(f"{name}: {args.count - len(different)} of {args.count} the "
              f"same, {len(far)} differ by more than 2 in the last place")
        for program, values, a, b in far[:args.show]:
            print(f"  {program[-2]:016x} ", *(f"{v:08x}" for v in values),
                  f" {a:08x} {b:08x}")


if __name__ == "__main__":
    main()
