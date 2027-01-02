"""Windows cplugin HTTP or native mpv AO comparison against the same boundary."""
import argparse
import http.client
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
import uuid

sys.path.insert(0, str(Path(__file__).parent))
from compare_wav import compare


def fetch_http(process, log, output):
    deadline = time.monotonic() + 60
    while process.poll() is None and time.monotonic() < deadline:
        if log.exists():
            text = log.read_text(errors='replace')
            endpoint = re.search(r'http://127\.0\.0\.1:(\d+)/joc\.wav', text)
            if endpoint:
                break
        time.sleep(0.02)
    else:
        raise RuntimeError(f'No HTTP endpoint, check {log}')
    conn = http.client.HTTPConnection('127.0.0.1', int(endpoint[1]), timeout=60)
    try:
        conn.request('GET', '/joc.wav', headers={'Range': 'bytes=0-'})
        response = conn.getresponse()
        if response.status != 206:
            raise RuntimeError(f'Unexpected HTTP status {response.status}')
        with output.open('xb') as f:
            shutil.copyfileobj(response, f)
        n = output.stat().st_size
        if response.getheader('Content-Range') != f'bytes 0-{n-1}/{n}':
            raise ValueError('incomplete range delivery')
    finally:
        conn.close()


def main():
    parser = argparse.ArgumentParser()
    for name in ('player', 'media', 'baseline'):
        parser.add_argument(name, type=Path)
    parser.add_argument('--work', required=True, type=Path)
    parser.add_argument('--model', type=Path)
    parser.add_argument('--ffmpeg', default='ffmpeg', help='FFmpeg executable for plugin PCM takeover')
    parser.add_argument('--layout', default='2.0')
    parser.add_argument('--pcm', action='store_true')
    parser.add_argument('--int24', action='store_true')
    parser.add_argument('--dialnorm', action='store_true', help='Apply Dolby Dialnorm at -31 dBFS')
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--native', action='store_true')
    mode.add_argument('--plugin', type=Path)
    args = parser.parse_args()
    if args.pcm and not args.model:
        parser.error('PCM takeover requires a model')
    if not args.baseline.is_file():
        parser.error('specify a baseline WAV')
    args.work.mkdir(parents=True, exist_ok=True)
    folder = Path(tempfile.mkdtemp(dir=args.work.resolve()))
    print('Capture directory', folder)
    wav = folder / ('native-AO.wav' if args.native else 'plugin-HTTP.wav')
    log = folder / 'plugin.log'
    ipc = r'\\.\pipe\joc-' + uuid.uuid4().hex
    cmd = [args.player.resolve(), '--no-config', '--no-load-scripts', '--no-osc',
           '--no-terminal', '--no-ytdl', '--no-resume-playback', '--no-save-position-on-quit',
           '--vo=null', '--audio-display=no', '--audio-channels=auto',
           '--input-ipc-server=' + ipc, '--log-file=' + str(folder / 'mpv.log')]
    opts = ['hrtf=' + args.model.resolve(strict=True).as_posix()] if args.model else [
        'binaural=no' if args.native else 'output=speaker', 'layout=' + args.layout]
    if args.int24:
        opts.append('int24=yes')
    if args.pcm:
        opts.append('pcm=yes')
    if args.dialnorm:
        opts.append('dialnorm=yes')
    if args.native:
        cmd += ['--ad=joc', '--ao=pcm', '--audio-format=float', '--ao-pcm-file=' + str(wav)]
        cmd += ['--ad-joc-' + opt for opt in opts]
    else:
        opts += ['attach=no', 'verbose=yes', 'log=' + log.as_posix()]
        if args.pcm:
            opts.append('ffmpeg=' + args.ffmpeg)
        cmd += ['--pause=yes', '--keep-open=yes', '--ao=null', '--script=' + str(args.plugin.resolve()),
                '--script-opts=' + ','.join('joc-' + opt for opt in opts)]
    cmd.append(args.media.resolve(strict=True))
    process = subprocess.Popen(cmd, cwd=folder, stdin=subprocess.DEVNULL,
                               creationflags=subprocess.CREATE_NO_WINDOW)
    try:
        if not args.native:
            fetch_http(process, log, wav)
            with open(ipc, 'r+b', buffering=0) as pipe:
                pipe.write(json.dumps({'command': ['quit']}).encode() + b'\n')
        if process.wait(timeout=3600 if args.native else 15):
            raise RuntimeError(f'mpv exited with {process.returncode}')
    finally:
        if process.poll() is None:
            process.kill()
            process.wait()
    if not compare(args.baseline, wav):
        raise SystemExit(1)


if __name__ == '__main__':
    main()
