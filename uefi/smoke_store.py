#!/usr/bin/env python3
"""PC Store integration. Real keyboard, disposable boot volume and local Store."""
import json
import os
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import socket
import subprocess
import tempfile
import threading
import time

from smoke_lan import ADDR, boot, make_disk, pc64

identity = threading.Event()
browse = threading.Event()


class Store(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        if self.headers.get("X-Pinstant-Profile") != "pc64":
            self.send_error(400, "expected PC hardware profile")
            return
        if self.path == "/api/v1/store":
            payload = {"store_id": "pc64-test", "name": "Keyboard test", "api_version": 1}
            identity.set()
        elif self.path.startswith("/api/v1/games?"):
            payload = {"games": [], "page": 1, "pages": 1, "total": 0}
            browse.set()
        else:
            payload = []
        raw = json.dumps(payload).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)


def check(folder, port):
    disk, key, _ = make_disk(folder)
    monitor = folder / "keys.sock"
    with boot(disk, monitor):
        state = pc64.wait_for(ADDR, key, False)
        assert 'store' in state
        if os.environ.get("TEST_LIVE_STORE"):
            end = time.monotonic() + 25
            while time.monotonic() < end and state['store'] != 'ready':
                time.sleep(.5)
                state = pc64.exchange(ADDR, key)
            assert state['store'] == 'ready' and state['store_results'] > 0, state
            print("PASS default HTTPS Store", state["store_results"], flush=True)

        with socket.socket(socket.AF_UNIX) as s:
            s.connect(str(monitor))
            s.recv(4096)

            def press(k, delay=.55):
                s.sendall(f"sendkey {k}\n".encode())
                time.sleep(delay)

            # Home -> Settings -> Stores -> activate list -> Add -> edit.
            for k in "q down down down down right ret down ret ret".split():
                press(k)
            codes = {":": "shift-semicolon", "/": "slash", ".": "dot"}
            for c in f"http://10.0.2.2:{port}q":
                press(codes.get(c, c), .2)
            press("backspace")
            press("ret")
            assert identity.wait(8), "typed URL was not checked"
            time.sleep(1)
            press("ret")
            assert browse.wait(10), "custom Store was not added"
            print("PASS URL entry, shortcut suppression, Backspace, check and add", flush=True)

    browse.clear()
    # No pairing on the second boot. Store access is independent of deployment.
    subprocess.run(["mdel", "-i", disk, "::/EFI/PINSTANT/LAN.KEY"], check=True)
    with boot(disk):
        # The saved identity is cached. A fresh browse proves the URL survived.
        assert browse.wait(40), "saved Store missing after restart"
        print("PASS unpaired cold boot and persisted Store", flush=True)


if __name__ == "__main__":
    with ThreadingHTTPServer(("127.0.0.1", 0), Store) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            with tempfile.TemporaryDirectory(prefix="pcstore-") as tmp:
                check(Path(tmp), server.server_port)
        finally:
            server.shutdown()
