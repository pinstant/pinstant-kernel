#!/usr/bin/env python3
"""Test HTTP server for test/net (host) and for on-Pi download tests.

  python3 server.py [port] [dir]

/file?size=N        deterministic bytes, Content-Length, Range, ETag, Date
/chunked?size=N     same bytes, Transfer-Encoding: chunked (odd chunk sizes)
/drop?size=N&at=M   like /file, but a non-Range request is cut after M bytes
/close?size=N       no Content-Length, body ends at connection close
/slow               headers promised, body never comes (timeout test)
/echo               PUT/POST: replies "len=<n> sha256=<hex>"
/api/v1/time        {"time": "<iso8601>"}
/static/<name>      files from [dir] with Range support
"""
import hashlib, os, sys, time, json
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse, parse_qs

def pattern(off, n):
    # byte i = (i * 7 + (i >> 11)) & 255 ; generated in bulk
    out = bytearray(n)
    for k in range(n):
        i = off + k
        out[k] = (i * 7 + (i >> 11)) & 255
    return bytes(out)

CACHE = {}
def blob(size):
    if size not in CACHE:
        CACHE.clear()
        CACHE[size] = pattern(0, size)
    return CACHE[size]

class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a):
        if os.environ.get("QUIET"): return
        super().log_message(*a)

    def send_range(self, data, etag, allow_drop_at=None):
        rng = self.headers.get("Range")
        start, end = 0, len(data) - 1
        status = 200
        if rng and rng.startswith("bytes="):
            a, b = rng[6:].split("-", 1)
            start = int(a); end = int(b) if b else len(data) - 1
            status = 206
        if self.command == "HEAD":
            body = b""
        body = data[start:end + 1]
        self.send_response(status)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("ETag", etag)
        if status == 206:
            self.send_header("Content-Range", "bytes %d-%d/%d" % (start, end, len(data)))
        self.end_headers()
        if self.command == "HEAD": return
        if allow_drop_at is not None and status == 200:
            self.wfile.write(body[:allow_drop_at]); self.wfile.flush()
            self.close_connection = True
            import socket
            try: self.connection.shutdown(socket.SHUT_RDWR)
            except Exception: pass
            return
        mv = memoryview(body)
        for i in range(0, len(body), 1 << 20):
            self.wfile.write(mv[i:i + (1 << 20)])

    def do_HEAD(self): self.do_GET()

    def do_GET(self):
        u = urlparse(self.path); q = parse_qs(u.query)
        size = int(q.get("size", ["1000"])[0])
        if u.path == "/file":
            return self.send_range(blob(size), '"f%d"' % size)
        if u.path == "/drop":
            return self.send_range(blob(size), '"d%d"' % size, int(q.get("at", ["1000"])[0]))
        if u.path == "/chunked":
            data = blob(size)
            self.send_response(200)
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            i, k = 0, 1
            while i < len(data):
                n = min(len(data) - i, (k * 7919) % 40000 + 1); k += 1
                self.wfile.write(b"%x;ext=1\r\n" % n + data[i:i + n] + b"\r\n"); i += n
            self.wfile.write(b"0\r\nX-Trailer: yes\r\n\r\n")
            return
        if u.path == "/close":
            data = blob(size)
            self.send_response(200)
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(data)
            self.close_connection = True
            return
        if u.path == "/slow":
            self.send_response(200)
            self.send_header("Content-Length", "100")
            self.end_headers(); self.wfile.flush()
            time.sleep(6)
            return
        if u.path == "/api/v1/time":
            b = json.dumps({"time": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(b)))
            self.end_headers(); self.wfile.write(b)
            return
        if u.path.startswith("/static/"):
            p = os.path.join(ROOT, os.path.basename(u.path[8:]))
            if os.path.isfile(p):
                with open(p, "rb") as f: data = f.read()
                return self.send_range(data, '"s%d"' % len(data))
        self.send_response(404); self.send_header("Content-Length", "0"); self.end_headers()

    def do_PUT(self):
        n = int(self.headers.get("Content-Length", "0"))
        h = hashlib.sha256(); left = n
        while left:
            c = self.rfile.read(min(left, 65536))
            if not c: break
            h.update(c); left -= len(c)
        b = ("len=%d sha256=%s" % (n - left, h.hexdigest())).encode()
        self.send_response(201)
        self.send_header("Content-Length", str(len(b)))
        self.end_headers(); self.wfile.write(b)
    do_POST = do_PUT

    def do_DELETE(self):
        self.send_response(204); self.end_headers()

port = int(sys.argv[1]) if len(sys.argv) > 1 else 8000
ROOT = sys.argv[2] if len(sys.argv) > 2 else "."
ThreadingHTTPServer(("0.0.0.0", port), H).serve_forever()
