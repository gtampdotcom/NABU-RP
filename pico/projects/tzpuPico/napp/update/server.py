# The PC's side of update.nap over WiFi: the .nap files of one folder and the screensavers of another, by HTTP, and an
# answer to the NABU's broadcast.
#   python server.py [plugins folder] [screensavers folder]
# The store's plugins folder if none is given, and the folder "screensavers" next to it.
# Leave it running and start update.nap on the NABU; Ctrl+C ends it. Only for your own network: anyone on it can read
# the folders' .nap files and screensavers, and nothing else; nothing is ever written. Windows asks about the firewall the first time:
# allow private networks.
#   /plugins/index.txt     a line for each: name, size, API version, CRC-32, version, title, with tabs between
#   /plugins/<name>.nap    the file
#   /screensavers/...      the same; one that is no .nap has API version 0, no version, and the CRC-32 of all of it
import http.server, os, re, socket, struct, sys, threading, time, zlib
from urllib.parse import unquote

PORT = 5818                                 # UDP, where update.nap asks, and the HTTP server's.

def entry(path, name):
    """The index's line for a file, or None if it is not a .nap's."""
    with open(path, 'rb') as f:
        h = f.read(4096)
    if len(h) < 64 or h[:4] != b'NAP1':
        return None
    abi, hdr = struct.unpack_from('<HH', h, 4)
    crc, = struct.unpack_from('<I', h, 28)
    clean = lambda b: re.sub(r'[^ -~]', '?', b.split(b'\0')[0].decode('latin-1'))
    ver = re.search(rb'(?:^|\n)version=([^\n\0]*)', h[64:hdr])
    return '%s\t%d\t%d\t%08X\t%s\t%s' % (name, os.path.getsize(path), abi, crc, clean(ver.group(1)) if ver else '', clean(h[32:64]))

def naps(folder):
    return sorted((x for x in os.listdir(folder) if re.fullmatch(r'[A-Za-z0-9_][A-Za-z0-9_.-]{0,57}\.nap', x, re.I)
                   and os.path.isfile(os.path.join(folder, x))), key=str.lower)

def savers(folder):
    return sorted((x for x in os.listdir(folder) if re.fullmatch(r"[A-Za-z0-9_][A-Za-z0-9_. ()'!,+-]{0,80}\.(nap|nabu|pak|mx1|mx2|rom)", x, re.I)
                   and os.path.isfile(os.path.join(folder, x))), key=str.lower)

def saver(path, name):
    """The index's line for a screensaver."""
    if name.lower().endswith('.nap'):
        return entry(path, name)
    with open(path, 'rb') as f:
        b = f.read()
    return '%s\t%d\t0\t%08X\t\t%s' % (name, len(b), zlib.crc32(b), os.path.splitext(name)[0]) if b else None

def index(folder, names=naps, line=entry):
    lines = [line(os.path.join(folder, x), x) for x in names(folder)]
    return ''.join(x + '\n' for x in lines if x).encode('ascii')

class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    timeout = 20
    folder = saverdir = None
    def do_GET(self):
        kind, _, name = unquote(self.path)[1:].partition('/')
        folder, names, line = {'plugins': (self.folder, naps, entry), 'screensavers': (self.saverdir, savers, saver)}.get(kind, (None, None, None))
        try:
            if folder is None or not os.path.isdir(folder):
                return self.send_error(404)
            if name == 'index.txt':
                data = index(folder, names, line)
            elif name in names(folder):     # Only what the folder lists.
                with open(os.path.join(folder, name), 'rb') as f:
                    data = f.read()
            else:
                return self.send_error(404)
        except OSError:
            return self.send_error(500)
        self.close_connection = True
        self.send_response(200)
        self.send_header('Content-Type', 'text/plain' if name == 'index.txt' else 'application/octet-stream')
        self.send_header('Content-Length', str(len(data)))
        self.send_header('Connection', 'close')
        self.end_headers()
        t0 = time.time()
        self.wfile.write(data)
        print('%s  %-16s %6.1fK' % (self.client_address[0], name, len(data) / 1024), flush=True)
    def log_message(self, fmt, *a):
        pass

class Server(http.server.ThreadingHTTPServer):
    allow_reuse_address = False             # On Windows it would let two run at once.
    daemon_threads = True
    def handle_error(self, request, client_address):
        print('%s  cut off' % client_address[0], flush=True)

def finder(u, port):
    while True:
        try:
            d, a = u.recvfrom(512)
        except OSError:                     # Windows: an answer nobody took.
            continue
        if d == b'NABU-STORE?':
            u.sendto(b'NABU-STORE! %d' % port, a)

def serve(folder, host='0.0.0.0', port=PORT, told=None, saverdir=None):
    """The server, running in the background. told: the port the answer gives (the tests')."""
    s = Server((host, port), type('H', (Handler,), {'folder': folder, 'saverdir': saverdir}))
    u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    u.bind((host, port))
    threading.Thread(target=finder, args=(u, told or port), daemon=True).start()
    threading.Thread(target=s.serve_forever, daemon=True).start()
    return s

if __name__ == '__main__':
    folder = sys.argv[1] if len(sys.argv) > 1 else r'C:\nabu\store\plugins'
    if not os.path.isdir(folder):
        sys.exit('No folder ' + folder)
    sdir = sys.argv[2] if len(sys.argv) > 2 else os.path.join(os.path.dirname(os.path.abspath(folder)), 'screensavers')
    try:
        serve(folder, saverdir=sdir)
    except OSError as e:
        sys.exit('Port %d is taken (is another one running?): %s' % (PORT, e))
    print('%d plugins in %s' % (len(index(folder).splitlines()), folder))
    print('%d screensavers in %s' % (len(index(sdir, savers, saver).splitlines()), sdir) if os.path.isdir(sdir) else 'No screensavers: there is no folder ' + sdir)
    print('Now run update.nap on the NABU. Ctrl+C ends it.', flush=True)
    try:
        while True:
            time.sleep(1)
    except KeyboardInterrupt:
        pass
