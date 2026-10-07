#!/usr/bin/env python3
"""Exercise archive download fallback, checksum rejection and atomic output."""
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import subprocess
import tempfile
import threading

ROOT = Path(__file__).resolve().parent.parent
PAYLOAD = b'pinned source fixture\n'
DIGEST = hashlib.sha256(PAYLOAD).hexdigest()

class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args): pass
    def do_GET(self):
        if self.path == '/missing':
            self.send_error(404)
            return
        self.send_response(200)
        self.end_headers()
        self.wfile.write(PAYLOAD if self.path == '/valid' else b'corrupt')

server = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
thread = threading.Thread(target=server.serve_forever, daemon=True)
thread.start()
base = f'http://127.0.0.1:{server.server_port}'
try:
    with tempfile.TemporaryDirectory() as temp:
        dest = Path(temp) / 'source.tar.gz'
        def download(*endpoints):
            return subprocess.run(['bash', str(ROOT/'scripts/download-source.sh'),
                str(dest), DIGEST, *(base+p for p in endpoints)], capture_output=True, text=True)
        for endpoints in [('/valid',), ('/missing', '/valid'), ('/corrupt', '/valid')]:
            result = download(*endpoints)
            assert result.returncode == 0, result.stderr
            assert dest.read_bytes() == PAYLOAD
            assert not list(dest.parent.glob('*.partial.*'))
        dest.write_bytes(b'previous verified archive')
        result = download('/missing', '/corrupt')
        assert result.returncode != 0
        assert dest.read_bytes() == b'previous verified archive'
        assert 'checksum mismatch' in result.stderr and 'download failed' in result.stderr
        assert not list(dest.parent.glob('*.partial.*'))
finally:
    server.shutdown()
    server.server_close()
    thread.join()
print('PASS: verified source download, endpoint fallback, corrupt payload rejection and atomic preservation')
