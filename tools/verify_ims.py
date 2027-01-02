"""Compare mpv's stereo PCM with AC-4-IMS-Deko for files and packet streams."""
import argparse
import array
import math
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from packet_input import add_packet_options, packet_input


def reference(args, source):
    cmd = [args.cli, source, '--stream', '--gain-db', str(args.gain), '--bands', str(args.bands)]
    if args.profile:
        cmd.extend(['--headphones', args.profile])
    if args.dialnorm:
        cmd.append('--dialnorm')
    out = subprocess.check_output(cmd, timeout=180)
    magic, version, rate, channels, count = struct.unpack_from('<4sIIIQ', out)
    if (magic, version, rate, channels, len(out)) != (b'IMSF', 1, 48000, 2, 24 + count * 8):
        raise ValueError('Unexpected AC-4-IMS-Deko stream format')
    if not args.int24:
        return out[24:]
    # mpv transports quantized samples as float. Round the product to
    # float32 before the CLI's truncation towards zero.
    scaled = array.array('f', (min(1, max(-1, x)) * 8388607
                               for x in memoryview(out)[24:].cast('f')))
    return array.array('f', (int(x) / 8388608 for x in scaled)).tobytes()


def capture(args, plugin, path, start, directory, mode=None):
    profile, gain, int24 = args.profile, args.gain, args.int24
    raw = directory / 'mpv.raw'
    log = directory / 'mpv.log'
    cmd = [args.stock if plugin else args.player, '--no-config', '--load-scripts=no',
           '--no-video', '--no-terminal', '--audio-channels=stereo', '--audio-format=float',
           '--ao=pcm', '--no-ao-pcm-waveheader', '--gapless-audio=no', '--hr-seek=yes',
           f'--ao-pcm-file={raw}', f'--log-file={log}']
    if start:
        cmd.append(f'--start={start / 48000:.10f}')
    flag = 'yes' if int24 else 'no'
    dialnorm = 'yes' if args.dialnorm else 'no'
    if plugin:
        opts = [f'joc-output={"binaural" if profile else "speaker"}',
                f'joc-gain-db={gain}', f'joc-int24={flag}', f'joc-ims-bands={args.bands}',
                f'joc-dialnorm={dialnorm}', f'joc-log={directory / "plugin.log"}']
        if profile:
            opts.append(f'joc-hrtf={profile}')
        cmd.extend([f'--script={args.plugin}', '--script-opts=' + ','.join(opts)])
    else:
        cmd.extend(['--ad=joc', f'--ad-joc-binaural={"yes" if profile else "no"}',
                    f'--ad-joc-gain-db={gain}', f'--ad-joc-int24={flag}',
                    f'--ad-joc-ims-bands={args.bands}', f'--ad-joc-dialnorm={dialnorm}'])
        if profile:
            cmd.append(f'--ad-joc-hrtf={profile}')
    with packet_input(path, mode) as (source, stdin):
        proc = subprocess.run([*cmd, source], stdin=stdin, timeout=180)
    messages = log.read_text(encoding='utf-8', errors='replace')
    if proc.returncode or not raw.is_file() or (
            mode and 'AC-4 IMS: packet input' not in messages):
        raise RuntimeError(messages[-1200:])
    return raw.read_bytes()


def check_packets(args, path, start, expected, mode):
    with tempfile.TemporaryDirectory() as temp:
        pcm = capture(args, False, path, start, Path(temp), mode)
    if len(pcm) != len(expected):
        raise ValueError(f'{mode} produced {len(pcm) // 8} frames, expected {len(expected) // 8}')
    # Container edits can leave a shorter drain than the file decoder uses.
    # Require the same timeline and allow small floating-point differences.
    peak = error = 0.0
    if pcm != expected:
        for a, b in zip(memoryview(pcm).cast('f'), expected.cast('f')):
            if not math.isfinite(a):
                raise ValueError('Non-finite IMS output')
            peak = max(peak, abs(b))
            error = max(error, abs(a - b))
    ok = error <= max(2e-6, peak * 1e-6)
    print('PASS' if ok else 'FAIL', mode, path.name, 'start', start,
          'samples', len(pcm) // 8, f'maximum absolute difference {error:.8g}', flush=True)
    return ok


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cli', type=Path, required=True)
    parser.add_argument('--player', type=Path, help='mpv.com built with ad_joc')
    parser.add_argument('--stock', type=Path, help='stock mpv.com')
    parser.add_argument('--plugin', type=Path, help='joc_mpv.dll')
    parser.add_argument('--profile', type=Path)
    parser.add_argument('--gain', type=float, default=0)
    parser.add_argument('--bands', type=int, default=64)
    parser.add_argument('--int24', action='store_true')
    parser.add_argument('--dialnorm', action='store_true', help='Apply IMS Dialnorm at -31 dBFS')
    add_packet_options(parser)
    parser.add_argument('--start', type=int, action='append', help='sample index, repeatable')
    parser.add_argument('files', nargs='+', type=Path)
    args = parser.parse_args()
    if bool(args.stock) != bool(args.plugin) or not (args.player or args.plugin):
        parser.error('supply --player and/or the pair --stock and --plugin')
    if args.packets and not args.player:
        parser.error('--http and --fd require --player')
    failures = 0
    for path in args.files:
        ref = reference(args, path)
        for start in args.start or [0]:
            if start < 0 or start * 8 >= len(ref):
                parser.error(f'sample {start} is outside {path.name}')
            expected = memoryview(ref)[start * 8:]
            for plugin in (False, True):
                if not (args.plugin if plugin else args.player):
                    continue
                with tempfile.TemporaryDirectory() as temp:
                    pcm = capture(args, plugin, path, start, Path(temp))
                ok = pcm == expected
                print('PASS' if ok else 'FAIL', 'plugin' if plugin else 'native', path.name,
                      'start', start, 'samples', len(pcm) // 8, 'expected', len(expected) // 8,
                      flush=True)
                if not ok:
                    mismatch = next((i for i, (x, y) in enumerate(zip(pcm, expected)) if x != y),
                                    min(len(pcm), len(expected)))
                    print('  first mismatch at', start + mismatch // 8, flush=True)
                    failures += 1
            for mode in args.packets or []:
                if not check_packets(args, path, start, expected, mode):
                    failures += 1
    return int(failures != 0)


if __name__ == '__main__':
    raise SystemExit(main())
