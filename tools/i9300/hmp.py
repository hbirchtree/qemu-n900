#!/usr/bin/env python3
"""Send HMP commands to a QEMU monitor socket. usage: hmp.py SOCK CMD..."""
import socket, sys, time
s = socket.socket(socket.AF_UNIX)
s.connect(sys.argv[1])
s.settimeout(3)
time.sleep(0.3)
try:
    s.recv(65536)
except socket.timeout:
    pass
for c in sys.argv[2:]:
    s.sendall((c + '\n').encode())
    time.sleep(1.0)
    try:
        print(s.recv(65536).decode(errors='replace'))
    except socket.timeout:
        pass
