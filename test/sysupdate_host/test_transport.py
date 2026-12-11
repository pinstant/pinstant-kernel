#!/usr/bin/env python3
"""Prove rejection of an untrusted, otherwise valid local certificate."""
import http.server
from pathlib import Path
import ssl
import subprocess
import tempfile
import threading
with tempfile.TemporaryDirectory(prefix='updater_tls_') as temporary:
    root = Path(temporary)
    subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '1',
                    '-keyout', str(root / 'key.pem'), '-out', str(root / 'cert.pem'),
                    '-subj', '/CN=localhost', '-addext', 'subjectAltName=DNS:localhost'],
                   check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), http.server.BaseHTTPRequestHandler)
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(root / 'cert.pem', root / 'key.pem')
    server.socket = context.wrap_socket(server.socket, server_side=True)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        subprocess.run(['./t', 'reject', f'https://localhost:{server.server_port}/'], check=True)
    finally:
        server.shutdown()
        server.server_close()
        thread.join()
