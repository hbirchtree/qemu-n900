#!/usr/bin/env python3
"""Boot the asusflo machine, run shell commands on its serial console and
take screendumps, then quit.

usage: flo-run.py [options] [--] COMMAND...
  -w DIR       work directory for sockets, logs and screendumps (default:
               a new directory under /tmp)
  -t SECONDS   time to wait for the shell prompt (default 180)
  -e           root file system on the eMMC image (images/emmc.img,
               opened as a snapshot); otherwise the initramfs only
  -q ARG       extra QEMU argument (repeatable)
  -a ARGS      extra kernel command line arguments
  COMMAND      a shell command; "@screendump NAME" saves NAME.ppm,
               "@sleep N" waits N seconds (still reading the console),
               "@monitor CMD" runs a monitor command

A thread keeps reading the serial socket the whole run: a client that
stops reading blocks QEMU's UART and freezes the guest.
"""
import os
import re
import socket
import subprocess
import sys
import tempfile
import threading
import time

# maemo-qemu, and the folder with zImage, the device tree, initramfs.cpio.gz
# and emmc.img (IMAGES, default images/asusflo)
D = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(
    __file__))))
IMAGES = os.environ.get('IMAGES') or os.path.join(D, 'images', 'asusflo')
PROMPT = rb'~ ?[#$] '


def connect(path, timeout=30):
    end = time.time() + timeout
    while True:
        try:
            s = socket.socket(socket.AF_UNIX)
            s.connect(path)
            return s
        except OSError:
            if time.time() > end:
                raise
            time.sleep(0.2)


class Console:
    def __init__(self, path, log):
        self.s = connect(path)
        self.buf = b''
        self.lock = threading.Lock()
        self.log = open(log, 'wb')
        self.alive = True
        threading.Thread(target=self.reader, daemon=True).start()

    def reader(self):
        while self.alive:
            try:
                d = self.s.recv(65536)
            except OSError:
                break
            if not d:
                break
            d = d.replace(b'\0', b'')
            self.log.write(d)
            self.log.flush()
            with self.lock:
                self.buf += d

    def wait_for(self, pattern, timeout):
        end = time.time() + timeout
        while time.time() < end:
            with self.lock:
                m = re.search(pattern, self.buf)
                if m:
                    out = self.buf[:m.start()]
                    self.buf = self.buf[m.end():]
                    return out
            time.sleep(0.05)
        return None

    def type(self, line):
        for ch in line + '\n':
            self.s.sendall(ch.encode())
            time.sleep(0.005)

    def run(self, line, timeout=120):
        with self.lock:
            self.buf = b''
        sep = ' ' if line.rstrip().endswith('&') else '; '
        self.type(line + sep + 'echo @@DONE$?@@')
        out = self.wait_for(rb'\n@@DONE(\d+)@@', timeout)
        return out


def monitor(path, cmd):
    """Run a monitor command, return its output"""
    s = connect(path)
    s.settimeout(5)
    time.sleep(0.2)
    try:
        s.recv(65536)
    except socket.timeout:
        pass
    s.sendall((cmd + '\n').encode())
    time.sleep(1)
    out = b''
    s.settimeout(0.5)
    try:
        while True:
            d = s.recv(65536)
            if not d:
                break
            out += d
    except socket.timeout:
        pass
    s.close()
    # the monitor echoes with cursor movements: keep the result lines
    return '\n'.join(l for l in out.decode(errors='replace').splitlines()
                     if not l.startswith('(qemu)') and '\x1b' not in l)


def main():
    args = sys.argv[1:]
    work, wait, emmc, extra, kargs = None, 180, False, [], ''
    while args and args[0].startswith('-'):
        a = args.pop(0)
        if a == '--':
            break
        if a == '-w':
            work = args.pop(0)
        elif a == '-t':
            wait = int(args.pop(0))
        elif a == '-e':
            emmc = True
        elif a == '-q':
            extra.append(args.pop(0))
        elif a == '-a':
            kargs += ' ' + args.pop(0)
    work = work or tempfile.mkdtemp(prefix='flo-')
    os.makedirs(work, exist_ok=True)
    ser, mon = os.path.join(work, 'serial.sock'), os.path.join(work, 'mon.sock')
    cmd = [os.environ.get('QEMU') or
           os.path.join(D, 'qemu/build/qemu-system-arm'), '-M', 'asusflo',
           '-kernel', os.path.join(IMAGES, 'zImage'),
           '-dtb', os.environ.get('FLO_DTB') or
           os.path.join(IMAGES, 'qcom-apq8064-asus-nexus7-flo.dtb'),
           '-initrd', os.path.join(IMAGES, 'initramfs.cpio.gz'),
           '-append', 'console=ttyMSM0,115200 loglevel=7' +
           (' emmcroot' if emmc else '') + kargs,
           '-serial', 'unix:%s,server=on,wait=off' % ser,
           '-monitor', 'unix:%s,server=on,wait=off' % mon,
           '-display', 'none']
    if emmc:
        cmd += ['-drive', 'if=sd,index=0,format=raw,snapshot=on,file=' +
                os.path.join(IMAGES, 'emmc.img')]
    cmd += extra
    q = subprocess.Popen(cmd, stdout=open(os.path.join(work, 'qemu.out'), 'wb'),
                         stderr=subprocess.STDOUT)
    print('work dir', work, 'qemu pid', q.pid, flush=True)
    try:
        con = Console(ser, os.path.join(work, 'serial.log'))
        if con.wait_for(PROMPT, wait) is None:
            print('FAIL: no shell prompt')
            return 1
        time.sleep(1)
        for c in args:
            if c.startswith('@screendump '):
                name = c.split()[1]
                monitor(mon, 'screendump ' + os.path.join(work, name + '.ppm'))
                print('== screendump', name, flush=True)
            elif c.startswith('@monitor '):
                print('== (qemu)', c[9:], flush=True)
                print(monitor(mon, c[9:]), flush=True)
            elif c.startswith('@sleep '):
                time.sleep(float(c.split()[1]))
            else:
                out = con.run(c)
                print('== $', c, flush=True)
                print(out.decode(errors='replace') if out is not None
                      else '(timed out)', flush=True)
        return 0
    finally:
        try:
            monitor(mon, 'quit')
        except OSError:
            pass
        try:
            q.wait(10)
        except subprocess.TimeoutExpired:
            q.kill()


if __name__ == '__main__':
    sys.exit(main())
