#!/usr/bin/env python3
"""Read-only web server for the curl machine (Python standard library only).

Serves the page, the frames and the run's status. It only ever opens files
for reading: it cannot change machine state.

    server.py --root RAMDISK --run RUNDIR [--bind 127.0.0.1] [--port 8350]

Routes
    /                      the page (web/index.html)
    /api/status            driver progress, current frame, ETA, checkpoints
    /api/frames            every frame file present, with its sha256 and size
    /api/expected          run/expected.json (simulator step counts and hashes)
    /api/manifest          run/manifest.json (handoff, versions, hashes)
    /favicon.svg, /favicon.ico, /apple-touch-icon.png   the icon (web/)
    /frames/NNNNNNNN.hex   a frame from the machine root
    /predicted/NNNNNNNN.hex  the simulator's frame (shown as a prediction)
"""
import argparse
import hashlib
import json
import os
import re
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "tools"))
import status as st  # noqa: E402

FRAME_BYTES = 16192 * 8

# Cache-Control, so a CDN in front (Cloudflare) can absorb the traffic.
# A finished frame never changes within a run (a restore recomputes the same
# bytes), so it can be cached for a day; a partial frame or a 404 is never
# cached. The live JSON is good for a few seconds (the page polls every 5 s).
# After a re-init, purge the CDN's cache.
DONE = "public, max-age=86400"
LIVE = "public, max-age=5"
SLOW = "public, max-age=60"
PAGE = "public, max-age=300"
ICON = "public, max-age=86400"
ICONS = {"/favicon.svg": "image/svg+xml", "/favicon.ico": "image/x-icon",
         "/apple-touch-icon.png": "image/png"}
NAME = re.compile(r"^/(frames|predicted)/([0-9a-f]{8})\.hex$")


class State:
    def __init__(self, root, run):
        self.root, self.run = root, run
        self.hashes = {}      # name -> (mtime, size, sha)
        self.samples = []     # (time, steps) for a recent rate
        self.lock = threading.Lock()

    def frames(self):
        d = os.path.join(self.root, "frames")
        out = []
        try:
            names = sorted(n for n in os.listdir(d) if re.match(r"^[0-9a-f]{8}\.hex$", n))
        except OSError:
            names = []
        for n in names:
            p = os.path.join(d, n)
            try:
                s = os.stat(p)
            except OSError:
                continue
            key = (s.st_mtime_ns, s.st_size)
            with self.lock:
                cached = self.hashes.get(n)
            if cached and cached[0] == key:
                sha = cached[1]
            elif s.st_size == FRAME_BYTES:
                with open(p, "rb") as f:
                    sha = hashlib.sha256(f.read()).hexdigest()
                with self.lock:
                    self.hashes[n] = (key, sha)
            else:
                sha = None    # still being written
            out.append({"hex": n[:-4], "n": int(n[:-4], 16), "size": s.st_size, "sha256": sha,
                        "mtime": s.st_mtime})
        return out

    def status(self):
        s = st.status(self.root, self.run)
        now = time.time()
        with self.lock:
            self.samples.append((now, s["driver"]["steps"]))
            self.samples = [x for x in self.samples if now - x[0] < 600]
            if len(self.samples) >= 2 and self.samples[-1][0] - self.samples[0][0] > 5:
                (t0, n0), (t1, n1) = self.samples[0], self.samples[-1]
                s["driver"]["rate_recent"] = (n1 - n0) / (t1 - t0) if t1 > t0 else None
        return s


def handler(state):
    class H(BaseHTTPRequestHandler):
        server_version = "curlmachine/1"

        def log_message(self, fmt, *args):
            pass

        def send(self, code, body, ctype, cache="no-store"):
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", cache)
            self.send_header("X-Content-Type-Options", "nosniff")
            self.end_headers()
            self.wfile.write(body)

        def json(self, obj, cache=LIVE):
            self.send(200, json.dumps(obj).encode(), "application/json", cache)

        def file(self, path, ctype, cache="no-store", whole=None):
            try:
                with open(path, "rb") as f:
                    body = f.read()
            except OSError:
                return self.send(404, b"not found\n", "text/plain")
            # a frame still being written must never be cached
            if whole is not None and len(body) != whole:
                cache = "no-store"
            self.send(200, body, ctype, cache)

        def do_GET(self):
            p = self.path.split("?", 1)[0]
            if p in ("/", "/index.html"):
                return self.file(os.path.join(HERE, "index.html"), "text/html; charset=utf-8", PAGE)
            if p in ICONS:
                return self.file(os.path.join(HERE, p[1:]), ICONS[p], ICON)
            if p == "/api/status":
                return self.json(state.status())
            if p == "/api/frames":
                return self.json(state.frames())
            if p == "/api/expected":
                return self.file(os.path.join(state.run, "expected.json"), "application/json", SLOW)
            if p == "/api/manifest":
                return self.file(os.path.join(state.run, "manifest.json"), "application/json", SLOW)
            m = NAME.match(p)
            if m:
                base = os.path.join(state.root, "frames") if m.group(1) == "frames" \
                    else os.path.join(state.run, "expected-frames")
                return self.file(os.path.join(base, m.group(2) + ".hex"), "text/plain", DONE,
                                 whole=FRAME_BYTES)
            self.send(404, b"not found\n", "text/plain")

        def do_HEAD(self):
            self.send(405, b"", "text/plain")

        do_POST = do_PUT = do_DELETE = do_PATCH = lambda self: self.send(405, b"read-only\n", "text/plain")

    return H


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", required=True)
    ap.add_argument("--run", required=True)
    ap.add_argument("--bind", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8350)
    a = ap.parse_args()
    srv = ThreadingHTTPServer((a.bind, a.port), handler(State(a.root, a.run)))
    print(f"curlmachine web: http://{a.bind}:{a.port}/", flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()
