#!/usr/bin/env python3
"""Repeatable boot and display test for the asusflo machine.

usage: asusflo-test.py [WORKDIR] [KMSCUBE_SECONDS]

Boots the postmarketOS kernel with the Alpine root file system on the
eMMC (as a snapshot: the image stays untouched) and checks:
 - a shell on the serial console with all four cores online;
 - the PMIC RTC and the eMMC;
 - the battery fuel gauge on GSBI1's I2C (full);
 - USB Ethernet (QEMU's usb-net) on the OTG port in host mode: DHCP and
   a ping to the gateway;
 - modetest's test pattern on the 1200x1920 panel (screendump);
 - kmscube on the Adreno 320 (Mesa freedreno, renderer "FD320") and with
   software rendering (llvmpipe): each runs to the end with exit status 0
   and fps reports, its cube shows on the panel;
 - no oops, RCU stall or lockup in the kernel log.
Exit status 0 when everything passes.
"""
import importlib.util
import os
import re
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location('florun',
                                              os.path.join(HERE, 'flo-run.py'))
florun = importlib.util.module_from_spec(spec)
spec.loader.exec_module(florun)
D = florun.D
IMAGES = florun.IMAGES


def ppm_stats(path):
    data = open(path, 'rb').read()
    _, dims, _, pix = data.split(b'\n', 3)
    w, h = map(int, dims.split())
    grey = colour = bars = 0
    n = 0
    for i in range(0, w * h * 3, 3 * 13):
        r, g, b = pix[i], pix[i + 1], pix[i + 2]
        n += 1
        if abs(r - 0x80) < 8 and abs(g - 0x80) < 8 and abs(b - 0x80) < 8:
            grey += 1
        elif max(r, g, b) - min(r, g, b) > 60:
            colour += 1
    return w, h, grey / n, colour / n


def kmscube(con, mon, work, name, env, want, run):
    """Run kmscube for about @run seconds, check it ran to the end with
    renderer @want and that the cube showed on the panel"""
    fails = []
    con.run('sleep 100000 | (%skmscube -c %d; echo "kmscube exit status $?")'
            ' > /tmp/k-%s.log 2>&1 &' % (env, run * 8, name))
    seen = False
    end = time.time() + run * 8 + 90
    text = ''
    shot = os.path.join(work, 'kmscube-%s.ppm' % name)
    while time.time() < end:
        time.sleep(3)
        if not seen:
            florun.monitor(mon, 'screendump ' + shot)
            w, h, grey, colour = ppm_stats(shot)
            if grey > 0.5 and colour > 0.02:
                seen = True
                print('%s: cube on the panel: %.0f%% grey, %.1f%% cube' %
                      (name, grey * 100, colour * 100))
        text = con.run('grep -v extensions /tmp/k-%s.log' % name).decode(
            errors='replace')
        if 'exit status' in text:
            break
    renderer = re.search(r'renderer: "([^"]*)"', text)
    fps = re.findall(r'\(([0-9.]+) fps\)', text)
    status = re.search(r'kmscube exit status (\d+)', text)
    print('%s: renderer %s, fps %s, exit status %s' %
          (name, renderer.group(1) if renderer else None, fps[-1:],
           status.group(1) if status else None))
    if not renderer or want not in renderer.group(1):
        fails.append('kmscube (%s) did not render with %s' % (name, want))
    if not status or status.group(1) != '0' or not fps:
        fails.append('kmscube (%s) did not run to the end' % name)
    if not seen:
        fails.append('the cube (%s) never showed on the panel' % name)
    con.run('kill %1 2>/dev/null; sleep 1')
    return fails


def main():
    work = sys.argv[1] if len(sys.argv) > 1 else tempfile.mkdtemp(
        prefix='asusflo-test-')
    run = int(sys.argv[2]) if len(sys.argv) > 2 else 15
    os.makedirs(work, exist_ok=True)
    ser, mon = (os.path.join(work, 'serial.sock'),
                os.path.join(work, 'mon.sock'))
    cmd = [os.environ.get('QEMU') or
           os.path.join(D, 'qemu/build/qemu-system-arm'), '-M', 'asusflo',
           '-kernel', os.path.join(IMAGES, 'zImage'),
           '-dtb', os.path.join(IMAGES, 'qcom-apq8064-asus-nexus7-flo.dtb'),
           '-initrd', os.path.join(IMAGES, 'initramfs.cpio.gz'),
           '-append', 'console=ttyMSM0,115200 loglevel=7 emmcroot',
           '-drive', 'if=sd,index=0,format=raw,snapshot=on,file=' +
           os.path.join(IMAGES, 'emmc.img'),
           '-serial', 'unix:%s,server=on,wait=off' % ser,
           '-monitor', 'unix:%s,server=on,wait=off' % mon,
           '-display', 'none',
           '-machine', 'otg-cable=on', '-netdev', 'user,id=n0',
           '-device', 'usb-net,netdev=n0']
    q = subprocess.Popen(cmd, stdout=open(os.path.join(work, 'qemu.out'),
                                          'wb'), stderr=subprocess.STDOUT)
    print('work dir', work, 'qemu pid', q.pid, flush=True)
    fails = []
    try:
        con = florun.Console(ser, os.path.join(work, 'serial.log'))
        t0 = time.time()
        if con.wait_for(rb'asusflo eMMC root', 240) is None or \
           con.wait_for(florun.PROMPT, 60) is None:
            print('FAIL: no shell on the eMMC root')
            return 1
        print('shell after %.0f s' % (time.time() - t0))
        time.sleep(2)

        out = con.run('cat /sys/devices/system/cpu/online; '
                      'grep -c ^processor /proc/cpuinfo; '
                      'grep "CPU part" /proc/cpuinfo | head -1; '
                      'cat /sys/class/rtc/rtc0/name; '
                      'cat /sys/block/mmcblk0/size').decode(errors='replace')
        print(out.strip())
        if '0-3' not in out:
            fails.append('not all four cores online')
        if '0x06f' not in out:
            fails.append('no Krait CPU part number')
        if 'rtc-pm8xxx' not in out and 'pm8xxx' not in out:
            fails.append('no PM8921 RTC')

        out = con.run('cat /sys/class/power_supply/bq27541-0/capacity; '
                      'insmod /lib/modules/*/usbnet/usbnet.ko; '
                      'insmod /lib/modules/*/usbnet/cdc_ether.ko; sleep 3; '
                      'ip link set usb0 up; udhcpc -i usb0 -n -q '
                      '-s /usr/share/udhcpc/default.script >/dev/null 2>&1;'
                      r' ping -c 2 $(ip route | awk "/default/ {print \$3}")'
                      ' | grep transmitted', 60).decode(errors='replace')
        print(out.strip())
        if not re.search(r'^100\s*$', out, re.M):
            fails.append('battery gauge not at 100 %')
        if '2 packets received' not in out:
            fails.append('no network over USB Ethernet')

        # modetest: the SMPTE pattern on the DSI connector
        out = con.run('modetest -M msm -c | grep -m1 connected')
        m = re.search(rb'^(\d+)\s+\d+\s+connected', out, re.M)
        if not m:
            fails.append('no connected DSI connector')
        else:
            con.run('sleep 1000 | modetest -M msm -s %s:1200x1920 '
                    '> /tmp/mt.log 2>&1 &' % m.group(1).decode())
            time.sleep(8)
            florun.monitor(mon, 'screendump ' +
                           os.path.join(work, 'modetest.ppm'))
            w, h, grey, colour = ppm_stats(os.path.join(work, 'modetest.ppm'))
            print('modetest: panel %dx%d, %.0f%% saturated colour' %
                  (w, h, colour * 100))
            if (w, h) != (1200, 1920) or colour < 0.5:
                fails.append('modetest pattern not on the panel')
            con.run('kill %1 2>/dev/null; sleep 1')

        # kmscube on the Adreno 320 (freedreno), then with llvmpipe;
        # a pipe on its stdin keeps it running
        for name, env, want in (('gpu', '', 'FD320'),
                                ('llvmpipe',
                                 'MESA_LOADER_DRIVER_OVERRIDE=kms_swrast ',
                                 'llvmpipe')):
            fails += kmscube(con, mon, work, name, env, want, run)

        log = open(os.path.join(work, 'serial.log'), 'rb').read().decode(
            errors='replace')
        for bad in ('Oops', 'rcu_sched self-detected stall',
                    'rcu: INFO: rcu_preempt', 'soft lockup', 'BUG:',
                    'Kernel panic'):
            if bad in log:
                fails.append('kernel log: ' + bad)
    finally:
        try:
            florun.monitor(mon, 'quit')
        except OSError:
            pass
        try:
            q.wait(10)
        except subprocess.TimeoutExpired:
            q.kill()

    for f in fails:
        print('FAIL:', f)
    print('PASS' if not fails else 'FAILED')
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
