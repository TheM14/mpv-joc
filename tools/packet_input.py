"""Exercise native AC-4 packet decoding without external media servers."""
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import re
import secrets
import subprocess
import threading


def add_packet_options(parser):
    parser.add_argument('--http', dest='packets', action='append_const', const='http',
                        help='also stream the input over loopback')
    parser.add_argument('--fd', dest='packets', action='append_const', const='fd',
                        help='also pass an open file descriptor without a path')


@contextmanager
def packet_input(path, mode):
    if not mode:
        yield path, subprocess.DEVNULL
        return
    if mode == 'fd':
        with path.open('rb') as stream:
            yield 'fd://0', stream
        return
    if mode != 'http':
        raise ValueError(f'Unknown input mode {mode}')
    # Exercise an extensionless URL without using a real server or credentials.
    route = '/items/' + secrets.token_hex(16) + '/download?original=1'
    size = path.stat().st_size
    mime = 'application/octet-stream' if path.suffix.lower() == '.ac4' else 'audio/mp4'

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_GET(self):
            if self.path != route:
                self.send_error(404)
                return
            match = re.fullmatch(r'bytes=(\d+)-(\d*)', self.headers.get('Range', ''))
            start = int(match[1]) if match else 0
            end = min(size - 1, int(match[2])) if match and match[2] else size - 1
            if start > end:
                self.send_error(416)
                return
            self.send_response(206 if match else 200)
            if match:
                self.send_header('Content-Range', f'bytes {start}-{end}/{size}')
            self.send_header('Accept-Ranges', 'bytes')
            self.send_header('Content-Type', mime)
            self.send_header('Content-Length', str(end - start + 1))
            self.end_headers()
            with path.open('rb') as stream:
                stream.seek(start)
                try:
                    while stream.tell() <= end:
                        chunk = stream.read(min(65536, end + 1 - stream.tell()))
                        if not chunk:
                            break
                        self.wfile.write(chunk)
                except ConnectionError:
                    pass  # mpv cancelled the request or sought elsewhere.

    with ThreadingHTTPServer(('127.0.0.1', 0), Handler) as server:
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        try:
            yield f'http://127.0.0.1:{server.server_port}{route}', subprocess.DEVNULL
        finally:
            server.shutdown()
            worker.join()
