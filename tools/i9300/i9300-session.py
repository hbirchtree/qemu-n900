#!/usr/bin/env python3
"""Drive an i9300 guest for test-kmscube.sh.

usage: i9300-session.py WORKDIR KMSCUBE_SECONDS LOAD_SECONDS IDLE_SECONDS

Talks to the serial console socket (WORKDIR/serial.sock) and the monitor
(WORKDIR/mon.sock); its own log of the session is WORKDIR/serial.log,
written by QEMU.
"""
import os
import re
import socket
import sys
import time

W, RUN, LOAD, IDLE = (sys.argv[1], int(sys.argv[2]), int(sys.argv[3]),
                      int(sys.argv[4]))
PROMPT = b'(none):~#'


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
            time.sleep(0.5)


class Console:
    def __init__(self, path):
        self.s = connect(path)
        self.s.settimeout(0.5)
        self.buf = b''
        self.before = b''

    def pump(self):
        try:
            d = self.s.recv(65536)
            if d:
                self.buf += d.replace(b'\0', b'')
        except socket.timeout:
            pass

    def wait_for(self, pattern, timeout):
        end = time.time() + timeout
        while time.time() < end:
            m = re.search(pattern, self.buf)
            if m:
                self.before = self.buf[:m.start()]
                self.buf = self.buf[m.end():]
                return m
            self.pump()
        return None

    def idle(self, seconds):
        """Wait while draining the console.  A client that stops reading
        fills the socket and blocks QEMU's UART write, freezing the whole
        guest (which then reports RCU stalls)."""
        end = time.time() + seconds
        while time.time() < end:
            self.pump()

    def type(self, line):
        # The UART FIFO is 16 bytes: type, don't paste
        for ch in line + '\n':
            self.s.sendall(ch.encode())
            time.sleep(0.02)

    def run(self, line, timeout=30):
        """Run a command, return its output (up to the next prompt)."""
        self.buf = b''
        sep = ' ' if line.rstrip().endswith('&') else '; '
        self.type(line + sep + 'echo @@DONE@@')
        m = self.wait_for(rb'\n@@DONE@@', timeout)
        out = self.before if m else self.buf
        self.wait_for(re.escape(PROMPT), 5)
        return m is not None, out


def monitor(cmd):
    s = connect(os.path.join(W, 'mon.sock'))
    s.settimeout(2)
    time.sleep(0.3)
    try:
        s.recv(65536)
    except socket.timeout:
        pass
    s.sendall((cmd + '\n').encode())
    time.sleep(2)
    s.close()


def screen_stats(path):
    data = open(path, 'rb').read()
    _, dims, _, pix = data.split(b'\n', 3)
    w, h = map(int, dims.split())
    grey = colour = 0
    for i in range(0, w * h * 3, 3 * 7):
        r, g, b = pix[i], pix[i + 1], pix[i + 2]
        if abs(r - 0x80) < 8 and abs(g - 0x80) < 8 and abs(b - 0x80) < 8:
            grey += 1
        elif max(r, g, b) - min(r, g, b) > 60:
            colour += 1
    n = (w * h + 6) // 7
    return grey / n, colour / n


def main():
    con = Console(os.path.join(W, 'serial.sock'))
    if not con.wait_for(re.escape(PROMPT), 180):
        print('FAIL: no shell prompt')
        return 1
    con.idle(5)
    ok, out = con.run('cat /sys/devices/system/cpu/online; '
                      'cd /sys/devices/system/cpu/cpu0/cpufreq; '
                      'cat scaling_governor; cd')
    print('cpus online, governor:',
          out.decode(errors='replace').split()[-2:])

    # kmscube quits on any input on its stdin ("user interrupted!"), so a
    # background kmscube on the console tty stops at the next command
    # typed.  Give it a pipe that stays quiet instead.
    # Run a fixed number of frames (at most 60 fps) and let kmscube end by
    # itself, so that its buffered output and exit status come through
    con.run('sleep 100000 | (kmscube -c %d; echo "kmscube exit status $?") '
            '> /tmp/k.log 2>&1 &' % (RUN * 60))
    # Loading Mesa and LLVM from the SD card takes a while the first time:
    # look at the panel every few seconds until the cube shows up
    text = ''
    grey = colour = 0
    end = time.time() + RUN * 4
    while time.time() < end:
        con.idle(5)
        monitor('screendump ' + os.path.join(W, 'screen.ppm'))
        grey, colour = screen_stats(os.path.join(W, 'screen.ppm'))
        if grey >= 0.5 and colour >= 0.02:
            break
        ok, out = con.run('grep -v extensions /tmp/k.log')
        if b'exit status' in out:
            break
    print('cube on the panel after %d s' % (RUN * 4 - (end - time.time())))
    # Then let it finish its frames
    while time.time() < end:
        ok, out = con.run('grep -v extensions /tmp/k.log')
        text = out.decode(errors='replace')
        if 'exit status' in text:
            break
        con.idle(5)
    con.run('kill %1 2>/dev/null')
    renderer = re.search(r'renderer: "([^"]*)"', text)
    fps = re.findall(r'\(([0-9.]+) fps\)', text)
    status = re.search(r'kmscube exit status (\d+)', text)
    print('renderer:', renderer.group(1) if renderer else None)
    print('fps reports:', fps[-3:])
    print('kmscube exit status:', status.group(1) if status else None)
    print('screen: %.0f%% grey background, %.1f%% coloured cube' %
          (grey * 100, colour * 100))

    result = 0
    if not renderer or renderer.group(1) != 'Mali400':
        print('FAIL: kmscube did not render on lima')
        result = 1
    if not status or status.group(1) != '0' or not fps:
        print('FAIL: kmscube did not run to the end')
        result = 1
    if grey < 0.5 or colour < 0.02:
        print('FAIL: the panel does not show the cube')
        result = 1

    if LOAD:
        con.run('for i in 1 2 3 4; do (while :; do :; done) & done')
        print('CPU load for %d s...' % LOAD)
        con.idle(LOAD)
        con.run('kill %1 %2 %3 %4 2>/dev/null; '
                'cat /sys/devices/system/cpu/cpu0/cpufreq/stats/total_trans')

    if os.environ.get('TIMER_STRESS'):
        # Reprogram the local timers of all cores with short random sleeps,
        # with idle gaps, and look for oversleeping
        secs = int(os.environ['TIMER_STRESS'])
        con.run('for c in 0 1 2 3; do (n=0; while [ $n -lt 1000000 ]; do '
                'usleep $((RANDOM % 3000)); n=$((n+1)); '
                '[ $((n % 500)) = 0 ] && sleep 1; done) & done')
        print('timer stress for %d s...' % secs)
        con.idle(secs)
        con.run('kill %1 %2 %3 %4 2>/dev/null')

    if IDLE:
        print('idle for %d s...' % IDLE)
        con.idle(IDLE)
        ok, out = con.run('cat /proc/uptime')
        if not ok:
            print('FAIL: the shell no longer answers')
            result = 1

    log = open(os.path.join(W, 'serial.log'), 'rb').read().decode(
        errors='replace')
    bad = re.findall(r'.*(rcu: INFO|detected stall|soft lockup|hung_task|'
                     r'BUG:|Oops|didn.t happen).*', log)
    for b in bad[:10]:
        print('KERNEL:', b.strip())
    if bad:
        print('FAIL: kernel reported problems')
        result = 1
    print('PASS' if result == 0 else 'FAILED')
    return result


sys.exit(main())
