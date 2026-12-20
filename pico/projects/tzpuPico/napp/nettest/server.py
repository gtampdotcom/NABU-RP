# The PC's side of nettest.nap: answers the NABU's broadcast, sends it a pattern and checks the one it sends.
# Run it, then nettest.nap on the NABU; Ctrl+C ends it. Only for your own network: it takes any connection, but it
# reads and writes no files. Windows asks about the firewall the first time: allow private networks.
import socket, sys, threading, time

PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 5817
HOST = sys.argv[2] if len(sys.argv) > 2 else '0.0.0.0'
PAT = 8209

def pattern():
    x, out = 0x4E414255, bytearray()
    for _ in range(PAT):
        x = (x * 1664525 + 1013904223) & 0xFFFFFFFF
        out.append(x >> 24)
    return bytes(out)
P = pattern()

def finder(u):
    while True:
        try:
            d, a = u.recvfrom(512)
        except OSError:                     # Windows: an answer nobody took.
            continue
        if d == b'NABU?':
            print('%s asked for a server' % a[0], flush=True)
            u.sendto(b'NABU!', a)

def client(c, a):
    c.settimeout(20)
    try:
        req = b''
        while not req.endswith(b'\n'):
            b = c.recv(1)
            if not b or len(req) > 20:
                return
            req += b
        n, t0 = int(req[1:], 16), time.time()
        if not 0 < n <= 1 << 26:
            return
        if req[:1] == b'D':
            data, sent = P * 8, 0           # Whole patterns: each piece from its start.
            try:
                while sent < n:
                    piece = data[:n - sent]
                    c.sendall(piece)
                    sent += len(piece)
                c.shutdown(socket.SHUT_WR)
                c.recv(1)                   # Until it closes.
            except OSError:
                pass                        # It stops when its time is over.
            print('%s: sent about %dK in %.1f s' % (a[0], sent // 1024, time.time() - t0), flush=True)
        elif req[:1] == b'U':
            got = bytearray()
            while len(got) < n:
                d = c.recv(65536)
                if not d:
                    break
                got += d
            good = bytes(got) == (P * (n // PAT + 1))[:n]
            c.sendall(b'OK' if good else b'NO')
            print('%s: got %dK in %.1f s, %s' % (a[0], len(got) // 1024, time.time() - t0, 'right' if good else 'WRONG'), flush=True)
    except (OSError, ValueError) as e:
        print('%s: %s' % (a[0], e), flush=True)
    finally:
        c.close()

u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
u.bind((HOST, PORT))
s = socket.socket()
s.bind((HOST, PORT))
s.listen()
s.settimeout(1)                             # So Ctrl+C is seen.
threading.Thread(target=finder, args=(u,), daemon=True).start()
print('Waiting for the NABU on port %d. Ctrl+C ends it.' % PORT, flush=True)
try:
    while True:
        try:
            c, a = s.accept()
        except socket.timeout:
            continue
        threading.Thread(target=client, args=(c, a), daemon=True).start()
except KeyboardInterrupt:
    pass
