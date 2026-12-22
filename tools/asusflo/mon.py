import socket,sys,time
s=socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.settimeout(2)
time.sleep(0.3)
try: s.recv(65536)
except: pass
for c in sys.argv[2:]:
    s.sendall((c+'\n').encode()); time.sleep(0.5)
    try: print(s.recv(65536).decode(errors='replace'))
    except Exception as e: print(e)
