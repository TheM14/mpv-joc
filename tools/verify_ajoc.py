"""Compare AC-4 A-JOC output from stock mpv plus cplugin and native ad_joc."""
import argparse
from array import array
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import math
from pathlib import Path
import re
import secrets
import subprocess
import sys
import tempfile
import threading

sys.path.insert(0, str(Path(__file__).resolve().parent))
from compare_wav import compare, layout


def capture(args, folder, plugin, url=None):
    name = 'http' if url else 'plugin' if plugin else 'native'
    output = folder / f'{name}.wav'
    log = folder / f'{name}.log'
    cmd = [args.stock if plugin else args.player, '--no-config', '--no-load-scripts',
           '--no-osc', '--no-ytdl', '--no-terminal', '--no-video', '--audio-channels=auto',
           '--audio-format=float', '--ao=pcm', f'--ao-pcm-file={output}', '--hr-seek=yes',
           f'--log-file={folder / "mpv.log" if plugin else log}']
    if args.start:
        cmd.append(f'--start={args.start}')
    if args.length:
        # mpv truncates (endpts - pts) * rate. Place the stop time halfway
        # between adjacent samples, then require the exact requested count.
        samples = round(args.length * 48000)
        cmd.append(f'--length={(samples + 0.5) / 48000:.10f}')
    options = [f'layout={args.layout}', f'dialnorm={"yes" if args.dialnorm else "no"}',
               f'int24={"yes" if args.int24 else "no"}']
    if args.profile:
        options.append(f'hrtf={args.profile.resolve().as_posix()}')
    if args.mode:
        options.append(f'mode={args.mode}')
    if args.force_ajoc_mode:
        options.append('force-ajoc-mode=yes')
    if plugin:
        options += [f'output={"binaural" if args.profile else "speaker"}', f'log={log.as_posix()}']
        cmd += [f'--script={args.plugin.resolve()}',
                '--script-opts=' + ','.join('joc-' + opt for opt in options)]
    else:
        options.append(f'binaural={"yes" if args.profile else "no"}')
        cmd += ['--ad=joc', *('--ad-joc-' + opt for opt in options)]
    result = subprocess.run([*cmd, url or args.file.resolve()], stdin=subprocess.DEVNULL, timeout=args.timeout)
    messages = log.read_text(encoding='utf-8', errors='replace') if log.exists() else ''
    marker = 'native AC-4 A-JOC' if plugin else 'AC-4 A-JOC:'
    if url:
        marker = 'AC-4 A-JOC: packet input'
    if plugin and 'unknown option joc-' in messages:
        raise RuntimeError(f'Plugin rejected an option\n{messages[:1500]}')
    if result.returncode or marker not in messages or not output.is_file():
        raise RuntimeError(f'{name} failed to play A-JOC\n{messages[-1500:]}')
    with output.open('rb') as stream:
        fmt, size = layout(stream)
    channels = 2 if args.profile else sum(map(int, args.layout.split('.')))
    if fmt[:3] != (3, channels, 48000):
        raise ValueError(f'{name} unexpected format {fmt}')
    if args.length and size // fmt[3] != round(args.length * 48000):
        raise ValueError(f'{name} unexpected sample count {size // fmt[3]}')
    return output


def check_http(args, folder, reference):
    # Exercise an extensionless URL without using a real server or credentials.
    route = '/items/' + secrets.token_hex(16) + '/download?original=1'
    size = args.file.stat().st_size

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
            self.send_header('Content-Type', 'audio/mp4')
            self.send_header('Content-Length', str(end - start + 1))
            self.end_headers()
            with args.file.open('rb') as stream:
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
            http = capture(args, folder, False, f'http://127.0.0.1:{server.server_port}{route}')
        finally:
            server.shutdown()
            worker.join()

    # Packet pre-roll and file index restoration can yield different filter
    # states. Report the difference and require the same output timeline.
    with reference.open('rb') as a, http.open('rb') as b:
        fmt, size = layout(a)
        if layout(b) != (fmt, size):
            raise ValueError('HTTP playback changed the sample count or format')
        peak = error = 0.0
        for pos in range(0, size, 1 << 18):
            count = min(size - pos, 1 << 18)
            x, y = array('f', a.read(count)), array('f', b.read(count))
            if not all(map(math.isfinite, y)):
                raise ValueError('Non-finite HTTP output')
            peak = max(peak, max(map(abs, x)))
            error = max(error, max(abs(l - r) for l, r in zip(x, y)))
        print(f'HTTP: {size // fmt[3]} frames, maximum absolute difference {error:.8g}')
        if error > max(2e-6, peak * 0.1):
            raise ValueError('HTTP output differs substantially from the local file')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--player', type=Path, required=True, help='native mpv.exe')
    parser.add_argument('--stock', type=Path, required=True, help='stock mpv.exe')
    parser.add_argument('--plugin', type=Path, required=True, help='joc_mpv.dll')
    output = parser.add_mutually_exclusive_group()
    output.add_argument('--layout', default='7.1')
    output.add_argument('--profile', type=Path, help='Rosella .personalized_headphone model')
    parser.add_argument('--mode', choices=('near', 'mid', 'far'), help='initial binaural distance')
    parser.add_argument('--force-ajoc-mode', action='store_true',
                        help='override object binaural modes with the selected distance')
    parser.add_argument('--dialnorm', action='store_true')
    parser.add_argument('--int24', action='store_true')
    parser.add_argument('--http', action='store_true', help='also stream an MP4 container over loopback')
    parser.add_argument('--start', type=float, default=0, help='seek target in seconds')
    parser.add_argument('--length', type=float, help='expected duration in seconds, within the file')
    parser.add_argument('--timeout', type=float, default=180, help='seconds per player')
    parser.add_argument('file', type=Path)
    args = parser.parse_args()
    if (args.mode or args.force_ajoc_mode) and not args.profile:
        parser.error('--mode and --force-ajoc-mode require --profile')
    if args.start < 0 or (args.length is not None and round(args.length * 48000) < 1) or args.timeout <= 0:
        parser.error('invalid start, length or timeout')
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        native = capture(args, folder, False)
        if not compare(native, capture(args, folder, True)):
            raise SystemExit('A-JOC PCM mismatch')
        if args.http:
            check_http(args, folder, native)


if __name__ == '__main__':
    main()
