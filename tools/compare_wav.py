"""Hash the complete PCM payload without conversion, ignoring only WAV metadata."""
import argparse
import hashlib
from pathlib import Path
import struct


def layout(stream):
    magic, length, wave = struct.unpack('<4sI4s', stream.read(12))
    if magic not in (b'RIFF', b'RF64') or wave != b'WAVE':
        raise ValueError('expected RIFF/RF64 WAVE')
    actual = stream.seek(0, 2)
    stream.seek(12)
    fmt = payload = rf64_size = None
    while stream.tell() < actual:
        tag, size = struct.unpack('<4sI', stream.read(8))
        start = stream.tell()
        if tag == b'ds64' and magic == b'RF64':
            length, rf64_size = struct.unpack('<QQ', stream.read(16))
        elif tag == b'fmt ':
            code, channels, rate, _, align, bits = struct.unpack('<HHIIHH', stream.read(16))
            mask, valid = 0, bits
            if code == 65534:
                if size < 40:
                    raise ValueError('incomplete extensible format')
                _, valid, mask, code = struct.unpack('<HHII', stream.read(12))
            if (code, bits) not in ((1, 16), (1, 24), (1, 32), (3, 32)) or not channels or \
                    not rate or align != channels * bits // 8:
                raise ValueError('invalid or unsupported PCM format')
            fmt = (code, channels, rate, align, bits, valid, mask)
        elif tag == b'data':
            if payload is not None:
                raise ValueError('multiple data chunks')
            if size == 0xffffffff:
                size = rf64_size
            if not size:
                raise ValueError('empty or unsized PCM')
            payload = start, size
        if start + size > actual:
            raise ValueError(f'truncated {tag!r} chunk')
        stream.seek(start + size + (size & 1))
    if length + 8 != actual or not fmt or not payload or payload[1] % fmt[3]:
        raise ValueError('inconsistent WAV size or incomplete audio frame')
    stream.seek(payload[0])
    return fmt, payload[1]


def compare(left, right):
    with Path(left).open('rb') as a, Path(right).open('rb') as b:
        fa, na = layout(a)
        fb, nb = layout(b)
        ha, hb = hashlib.sha256(), hashlib.sha256()
        first = None
        for pos in range(0, max(na, nb), 1 << 20):
            x = a.read(min(1 << 20, max(na - pos, 0)))
            y = b.read(min(1 << 20, max(nb - pos, 0)))
            ha.update(x)
            hb.update(y)
            if first is None and x != y:
                first = pos + next((i for i, pair in enumerate(zip(x, y)) if pair[0] != pair[1]),
                                   min(len(x), len(y)))
    for name, fmt, size, h in [(left, fa, na, ha), (right, fb, nb, hb)]:
        print(name, 'format', fmt, 'frames', size // fmt[3], 'SHA-256', h.hexdigest())
    if fa != fb:
        print('Different sample formats, layouts or rates')
    elif first is not None:
        print('First difference at byte', first, 'frame', first // fa[3],
              'channel', (first % fa[3]) * 8 // fa[4] + 1)
    return fa == fb and na == nb and first is None


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('left')
    parser.add_argument('right')
    args = parser.parse_args()
    raise SystemExit(0 if compare(args.left, args.right) else 1)
