#!/usr/bin/env python3
"""Runs inside a test guest: mirror.py FOLDER. A release's own files over loopback, as pkg.put.gd serves them.

FOLDER holds the genuine SHA256SUMS, SHA256SUMS.minisig, .zsync and AppImage of one release, and `mode`:

  whole      the genuine files, but a request for parts of the image is answered with the whole of it
  image      the image with its last byte changed
  sums       that image, and a SHA256SUMS rewritten to match it
  unsigned   the genuine files without the signature

It writes `port`, and one line for each request to `requests.jsonl`.
"""
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import sys

FOLDER = Path(sys.argv[1])


def changed(path):
    data = path.read_bytes()
    return data[:-1] + bytes([data[-1] ^ 1])


def answer(name):
    """(status, bytes) for a file in the current mode."""
    mode, path = (FOLDER / 'mode').read_text().strip(), FOLDER / name
    if not path.is_file() or name in ('mode', 'port', 'requests.jsonl') or (mode == 'unsigned' and name.endswith('.minisig')):
        return 404, b''
    if name.endswith('.AppImage') and mode in ('image', 'sums'):
        return 200, changed(path)
    if name == 'SHA256SUMS' and mode == 'sums':
        image = next(FOLDER.glob('*.AppImage'))
        genuine, other = (hashlib.sha256(data).hexdigest().encode() for data in (image.read_bytes(), changed(image)))
        return 200, path.read_bytes().replace(genuine, other)
    return 200, path.read_bytes()


class Mirror(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_HEAD(self):
        self.do_GET(False)

    def do_GET(self, body=True):
        name = self.path.rpartition('/')[2]
        status, data = answer(name)
        with (FOLDER / 'requests.jsonl').open('a') as log:
            log.write(json.dumps(dict(file=name, status=status, part=bool(self.headers.get('Range')))) + '\n')
        self.send_response(status)
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        if body:
            try:
                self.wfile.write(data)
            except (BrokenPipeError, ConnectionResetError):
                pass


if __name__ == '__main__':
    server = ThreadingHTTPServer(('127.0.0.1', 0), Mirror)
    (FOLDER / 'port').write_text(str(server.server_port))
    server.serve_forever()
