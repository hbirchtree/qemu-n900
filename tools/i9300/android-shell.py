#!/usr/bin/env python3
"""Run shell commands on an Android guest's serial console.

usage: android-shell.py SERIAL_SOCK [--timeout S] CMD...

QEMU must have the console on a listening socket, e.g.
  -chardev socket,id=ser,path=serial.sock,server=on,wait=off,logfile=serial.log
  -serial chardev:ser
Each CMD runs in the console shell (init's "console" service on
userdebug builds); its output is printed.  The script drains the socket the
whole time it is connected and disconnects at the end, so the guest never
blocks on a full serial line.
"""
import re
import socket
import sys
import time

args = sys.argv[1:]
sock = args.pop(0)
timeout = 60.0
if args and args[0] == '--timeout':
    args.pop(0)
    timeout = float(args.pop(0))

s = socket.socket(socket.AF_UNIX)
s.connect(sock)
s.settimeout(0.2)
buf = b''


def pump(seconds):
    global buf
    end = time.time() + seconds
    while time.time() < end:
        try:
            d = s.recv(65536)
            if d:
                buf += d.replace(b'\0', b'')
        except socket.timeout:
            pass


def send(data):
    """Type at a moderate pace so the shell's line editor keeps up"""
    for i in range(0, len(data), 32):
        s.sendall(data[i:i + 32])
        pump(0.02)


pump(0.5)
send(b'\n')
pump(1.0)
buf = b''
for n, cmd in enumerate(args):
    mark = 'END%d_%d' % (n, int(time.time()))
    # the marker is built by the shell so the echoed line does not match
    send(('%s; echo E""ND%d_%s\n' % (cmd, n, mark[len('END%d_' % n):]))
         .encode())
    end = time.time() + timeout
    while time.time() < end and mark.encode() not in buf:
        pump(0.3)
    out = buf.split(mark.encode())[0].decode(errors='replace')
    buf = buf.split(mark.encode(), 1)[1] if mark.encode() in buf else b''
    # drop the echoed command line and kernel log lines
    lines = [l for l in out.replace('\r', '').split('\n')[1:]
             if not re.match(r'^\[\s*\d+\.\d+\]', l)]
    print('$ ' + cmd)
    print('\n'.join(lines).rstrip())
s.close()
