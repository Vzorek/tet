"""The page built to work without a service (docs/admin-internals.md), with a simulated root at a fake USB of the browser.

    python3 admin/test/offline.py <a Wasm build>/static
"""
import functools
import hashlib
import http.server
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import tty

from simulated_root import Root

here = pathlib.Path(__file__).resolve().parent
golden = bytes.fromhex((here.parents[1] / 'test/fixtures/package-golden.hex').read_text().strip())

class Files(http.server.SimpleHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    def log_message(self, *_): pass
    def end_headers(self):
        # What Studio's host sends with everything.
        self.send_header('Cross-Origin-Opener-Policy', 'same-origin')
        self.send_header('Cross-Origin-Embedder-Policy', 'require-corp')
        self.send_header('X-Content-Type-Options', 'nosniff')
        super().end_headers()
    def send_head(self):
        del self.headers['If-Modified-Since']  # It tells versions apart by the second only.
        return super().send_head()
Files.extensions_map |= {'.js': 'text/javascript', '.webmanifest': 'application/manifest+json'}

with tempfile.TemporaryDirectory() as directory:
    # Beside something else, as Studio is.
    shutil.copytree(sys.argv[1], directory + '/admin')
    (pathlib.Path(directory) / 'index.html').write_text('Studio')
    (pathlib.Path(directory) / 'game.tet').write_bytes(golden)
    server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Files, directory=directory))
    server.handle_error = lambda *_: None  # A browser hangs up as it likes.
    threading.Thread(target=server.serve_forever, daemon=True).start()
    root = Root()
    root.classes, root.types = ['player', 'root'], {'badge': ['player']}
    root.fields = {0: ['10001.1.0.ff'], 1: []}
    root.params = [['hit', 100, 1, 1000]]
    root.shared = [40]
    root.waiting[0x020000000031] = dict(type='badge', name='box-1', at=time.monotonic())
    root.devices = [dict(id=0x020000000001, **{'class': 1}, kind='root', heard=None, broken=False, values=''),
                    dict(id=0x020000000010, **{'class': 0}, kind='member', type='badge', heard=700, broken=False, values='5')]
    tty.setraw(root.slave)
    env = dict(os.environ, ADMIN_URL=f'http://127.0.0.1:{server.server_port}/admin/', STATIC=directory + '/admin', GAME=directory + '/game.tet', ROOT_TTY=os.ttyname(root.slave))
    try:
        subprocess.run(['node', str(here / 'offline-browser.mjs')], env=env, check=True)
        assert root.objects[int(hashlib.sha256(golden).hexdigest()[:16], 16)] == golden
        assert not any('skull' in c or '1f5fbf' in c for c in root.commands), root.commands  # Map icons stay in the page's workspace.
        assert sum(c.startswith('create ') for c in root.commands) == 2, root.commands  # One by each kind of USB, and no more as it was pulled out and reloaded.
    finally:
        root.stop = True
        root.thread.join(timeout=2)
