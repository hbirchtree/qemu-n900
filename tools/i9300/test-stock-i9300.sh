#!/bin/sh
# Regression test for Samsung's stock firmware (I9300XXUGNH4) on -M i9300:
# boot the unmodified boot.img, wait for the setup wizard, press the power
# key (sendkey power), and check that the panel is on and shows the wizard
# with its colours (the blue gradient at the top, white text).
#
# usage: test-stock-i9300.sh [seconds to wait, default 600]
# env BOOT (unpacked boot.img: kernel, ramdisk, info.txt) and EMMC (the eMMC
# built for it with mkandroid-emmc.py).  The eMMC is opened with
# snapshot=on.  Work files go to WORK (default ./test-stock).
# Exit status 0 on success.
set -u
T=$(cd "$(dirname "$0")" && pwd)
D=$(cd "$T/../.." && pwd)
WAIT=${1:-600}
BOOT=${BOOT:?set BOOT to the unpacked boot.img (unpackbootimg.py)}
EMMC=${EMMC:?set EMMC to the eMMC image (mkandroid-emmc.py)}
W=${WORK:-$PWD/test-stock}
mkdir -p "$W"
rm -f "$W"/*.ppm "$W"/screen.png
WORK=$W APPEND="console=ttySAC2,115200 loglevel=1 androidboot.debug_level=0x4f4c androidboot.bootloader=I9300XXUGNH4" \
    "$T/run-android-i9300.sh" "$BOOT" "$EMMC" > "$W/qemu.out" 2>&1 &
QPID=$!
trap 'kill $QPID 2>/dev/null' EXIT
hmp() { python3 -I "$T/hmp.py" "$W/mon.sock" "$@" | tr -d '\r'; }
vidcon0() { hmp "xp /1wx 0x11c00000" | sed -n 's/^11c00000: //p'; }

sleep "$WAIT"
if ! kill -0 $QPID 2>/dev/null; then
    echo "FAIL: QEMU exited"; exit 1
fi
# The screen has gone dark by now; the power key turns it on
hmp "sendkey power 200" > /dev/null
on=
for i in $(seq 1 30); do
    case $(vidcon0) in *[13579bdf]) on=$i; break ;; esac
    sleep 1
done
if [ -z "$on" ]; then
    echo "FAIL: the power key did not turn the panel on"; exit 1
fi
sleep 4
hmp "screendump $W/screen.ppm" > /dev/null
python3 -I "$T/ppm2png.py" "$W/screen.ppm" "$W/screen.png" 2
python3 -I - "$W/screen.ppm" <<'EOF'
import re, sys
d = open(sys.argv[1], "rb").read()
m = re.match(rb"P6\s+(\d+)\s+(\d+)\s+255\s", d)
w, h = int(m.group(1)), int(m.group(2))
px = d[m.end():]
def pixel(x, y):
    i = (y * w + x) * 3
    return px[i], px[i + 1], px[i + 2]
# the gradient behind "Samsung GALAXY": more blue than red
top = [pixel(x, y) for y in range(80, 240, 8) for x in range(0, w, 16)]
r = sum(p[0] for p in top) / len(top)
b = sum(p[2] for p in top) / len(top)
bright = sum(1 for i in range(0, len(px), 3 * 7) if px[i] > 200 and
             px[i + 1] > 200 and px[i + 2] > 200)
print(f"panel on; top of the screen: red {r:.0f}, blue {b:.0f}; "
      f"white pixels: {bright}")
if b <= r + 10:
    sys.exit("FAIL: the wizard's gradient is not blue (red and blue swapped?)")
if bright < 200:
    sys.exit("FAIL: no white text on the screen")
print("PASS")
EOF
