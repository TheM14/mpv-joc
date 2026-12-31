"""Build the native player, check the SDK and stage only Windows runtime files."""
import argparse
import ctypes
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).parent))
from deps import LOCK, sha
from compare_wav import compare
from ucrt64 import provision


def run(*cmd, **kwargs):
    subprocess.run(cmd, check=True, **kwargs)


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def check_speaker_maps(runtime, adapter):
    class SpeakerMap(ctypes.Structure):
        _fields_ = [('mpv', ctypes.c_char * 64), ('mask', ctypes.c_uint64),
                    ('order', ctypes.c_uint8 * 16)]

    renderer = ctypes.CDLL(str(runtime / 'dekophony_equal_power.dll'))
    names = ctypes.POINTER(ctypes.c_char_p)()
    query = renderer.dekophony_equal_power_layout
    query.argtypes = [ctypes.c_char_p, ctypes.POINTER(type(names))]
    query.restype = ctypes.c_uint
    translate = adapter.joc_map_speakers
    translate.argtypes = [ctypes.c_char_p, ctypes.POINTER(SpeakerMap)]
    translate.restype = ctypes.c_uint
    # Compare against the actual interleaved order, not the scene's geometry.
    speakers = dict(zip(b'L R C LFE Lrs Rrs Ls Rs Ltf Rtf Ltr Rtr Lw Rw Ltm Rtm'.split(),
                        b'fl fr fc lfe bl br sl sr tfl tfr tbl tbr wl wr tsl tsr'.split(), strict=True))
    bits = dict(zip(speakers, [0, 1, 2, 3, 4, 5, 9, 10, 12, 14, 15, 17, 31, 32, 36, 37], strict=True))
    for layout in b'2.0 3.1 4.0 5.1 6.0 7.1 5.1.2 5.1.4 7.1.2 7.1.4 9.1.4 9.1.6'.split():
        n = query(layout, ctypes.byref(names))
        mapped = SpeakerMap()
        require(n and translate(layout, ctypes.byref(mapped)) == n, f'Missing layout {layout!r}')
        positions = [bits[s] for s in names[:n]]
        require(mapped.mpv == b'-'.join(speakers[s] for s in names[:n]) and
                mapped.mask == sum(1 << b for b in positions) and
                mapped.order[:n] == sorted(range(n), key=positions.__getitem__),
                f'Incorrect speaker mapping for {layout!r}')
    print('Verified native and masked speaker order against Dekophony')


def verify_sdk(root, config, paths, info):
    runtime = root / config
    sdk = root / 'sdk' / config
    src = Path(paths['dekophony']) / 'include'
    for header in src.rglob('*.h'):
        require(sha(header) == sha(sdk / 'include' / header.relative_to(src)),
                f'Inconsistent SDK header {header.name}')
    require((sdk / 'lib/dekophony_core.lib').stat().st_size, 'Empty import library')
    libraries = [runtime / f'dekophony_{m}.dll' for m in LOCK['dekophony']['modules']]
    for file in libraries:
        require(file.stat().st_size, f'Empty {file.name}')
    core = ctypes.CDLL(str(libraries[0]))
    core.dekophony_version_string.restype = ctypes.c_char_p
    version = core.dekophony_version_string().decode()
    abi = core.dekophony_abi_version()
    require(abi == LOCK['dekophony']['abi'], f'Unexpected Dekophony ABI {abi}')
    if not info['development']:
        require('v' + version == LOCK['dekophony']['version'], 'Unexpected Dekophony version')
    for name in ('create', 'push', 'pull', 'flush', 'status', 'reset', 'destroy'):
        getattr(core, 'dekophony_stream_' + name)
    getattr(core, 'dekophony_parse_eac3_frame')
    plugin = runtime / 'joc_mpv.dll'
    getattr(ctypes.CDLL(str(plugin)), 'mpv_open_cplugin')
    adapter = ctypes.CDLL(str(runtime / 'mpv_joc_eac3.dll'))
    check_speaker_maps(runtime, adapter)
    require(info['ac4ajoc']['commit'] == LOCK['ac4ajoc']['commit'], 'Unexpected A-JOC revision')
    for name in ('open', 'read', 'indexed', 'close'):
        getattr(adapter, 'joc_ac4_' + name)
    if 'ac4ims' in info:
        require((sdk / 'include/joc_ims.h').is_file(), 'Missing IMS header in the native SDK')
        for name in ('open', 'count', 'read', 'close'):
            getattr(adapter, 'joc_ims_' + name)
    info['runtime'] = dict(version=version, abi=abi, configuration=config)
    info['compiler'] = (root / 'compiler.txt').read_text().strip()
    print(f'Dekophony {version}, ABI {abi}, {len(libraries)} runtime libraries')
    return libraries, plugin


def stage(folder, entries, info):
    folder.mkdir(parents=True, exist_ok=True)
    expected = set()
    for src, rel in entries:
        require(src.stat().st_size, f'Empty runtime file {src.name}')
        dest = folder / rel
        dest.parent.mkdir(exist_ok=True)
        shutil.copyfile(src, dest)
        expected.add(dest)
    record = folder / 'build-info.json'
    unexpected = set(p for p in folder.rglob('*') if p.is_file()) - expected - {record}
    require(not unexpected, f'Unexpected files in staging directory: {unexpected}')
    files = {p.relative_to(folder).as_posix(): sha(p) for p in sorted(expected)}
    record.write_text(json.dumps(dict(info, files=files), indent=2) + '\n')


def imports(programs, bindir):
    system = Path(os.environ['SystemRoot']) / 'System32'
    queue = list(programs)
    seen = {p.name.lower() for p in programs}
    for exe in queue:
        data = subprocess.check_output([bindir / 'objdump.exe', '-p', exe])
        names = set(re.findall(rb'DLL Name:\s*([^\r\n]+)', data))
        for raw in sorted(names):
            name = raw.decode().strip().lower()
            if name in seen or name.startswith(('api-ms-', 'ext-ms-')):
                continue
            seen.add(name)
            if (bindir / name).is_file():
                queue.append(bindir / name)
            else:
                require((system / name).is_file(), f'Missing {name} required by {exe.name}')
    return queue


def build_player(root, paths, info, libraries):
    prefix, packages = provision(root)
    bindir = prefix / 'bin'
    # Keep unrelated compilers, codecs and pkg-config files out of the build.
    system = Path(os.environ['SystemRoot'])
    os.environ.update(PATH=os.pathsep.join(map(str, [
        bindir, system / 'System32', system, prefix.parent / 'usr/bin'])),
        CC='gcc', CXX='g++', MSYSTEM='UCRT64', PKG_CONFIG_PATH=str(prefix / 'lib/pkgconfig'),
        GIT_CEILING_DIRECTORIES=str(root / 'sources'))
    for key in ('PKG_CONFIG_LIBDIR', 'CFLAGS', 'CXXFLAGS', 'LDFLAGS', 'CPATH', 'LIBRARY_PATH'):
        os.environ.pop(key, None)
    work = root / ('native-' + info['mpv']['tree'][:12] + '-' + prefix.parent.name)
    sdk = (root / 'sdk/Release').as_posix()
    options = ['--buildtype=release', '-Dgpl=false', '-Dlua=luajit', '--wrap-mode=nodownload']
    args = ['--reconfigure'] if (work / 'meson-private/coredata.dat').exists() else []
    run(bindir / 'meson.exe', 'setup', *args, work, paths['mpv'], *options, '-Ddekophony-dir=' + sdk)
    targets = ('mpv.exe', 'mpv.com', 'libmpv-2.dll')
    run(bindir / 'ninja.exe', '-C', work, *targets)
    files = imports([work / name for name in targets] + libraries +
                    [root / 'Release/mpv_joc_eac3.dll'], bindir)
    info.update(msys2=LOCK['ucrt64']['msys2'], ucrt64_packages=packages, meson_options=options)
    output = root / artifact_dir(info) / 'player'
    stage(output, [(p, p.name) for p in files], info)
    smoke(root, output, bindir / 'ffmpeg.exe', system, 'ac4ims' in info)


def check_bed(player, elementary):
    """Exercise the packet decoder without requiring licensed JOC test media."""
    class Frame(ctypes.Structure):
        _fields_ = [('data', ctypes.c_void_p), ('size', ctypes.c_size_t),
                    ('pcm', ctypes.POINTER(ctypes.c_float)), ('channels', ctypes.c_uint),
                    ('warning', ctypes.c_char_p)]

    lib = ctypes.CDLL(str(player / 'mpv_joc_eac3.dll'))
    lib.joc_bed_create.argtypes = [ctypes.c_int, ctypes.c_int]
    lib.joc_bed_create.restype = ctypes.c_void_p
    lib.joc_bed_destroy.argtypes = [ctypes.c_void_p]
    lib.joc_bed_destroy.restype = None
    lib.joc_bed_push.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t]
    lib.joc_bed_next.argtypes = [ctypes.c_void_p, ctypes.POINTER(Frame)]
    # The synthetic 48 kHz CBR fixture has four equally sized 5.1 frames.
    size = len(elementary) // 4
    require(size and len(elementary) == size * 4, 'Unexpected test stream size')
    packets = [elementary[i:i + size] for i in range(0, len(elementary), size)]

    def energy(dialnorm):
        decoder = lib.joc_bed_create(0, dialnorm)
        require(decoder, 'Could not create the native E-AC-3 decoder')
        total = 0.0
        count = 0
        try:
            for packet in [*packets, None]:
                require(lib.joc_bed_push(decoder, packet, size if packet else 0), 'Bed push failed')
                frame = Frame()
                while (rc := lib.joc_bed_next(decoder, ctypes.byref(frame))) > 0:
                    require(count < 4 and frame.size == size and
                            ctypes.string_at(frame.data, size) == packets[count], 'Unpaired metadata')
                    require(frame.channels == 6 and not frame.warning, 'Invalid decoded bed')
                    total += sum(x * x for x in frame.pcm[:1536 * frame.channels])
                    count += 1
                require(rc == 0, 'Native E-AC-3 decode failed')
            require(count == 4 and total > 0, 'Missing carrier frame at EOF')
            return total
        finally:
            lib.joc_bed_destroy(decoder)

    change = 10 * math.log10(energy(True) / energy(False))
    require(abs(change + 11) < 0.001, f'Unexpected Dialnorm change: {change} dB')
    print('Native 5.1 frame pairing, drain and Dialnorm passed')


def smoke(root, player, ffmpeg, system, ims):
    # A four-frame non-JOC stream used to lose pending packets and EOF while
    # switching to ad_lavc. Check both the child decoder and the plugin probe.
    with tempfile.TemporaryDirectory(dir=root) as tmp:
        tmp = Path(tmp)
        media = tmp / 'plain.mp4'
        # Use a non-neutral dialogue level so a leaked JOC setting would change fallback PCM.
        run(ffmpeg, '-v', 'error', '-f', 'lavfi', '-i', 'sine=sample_rate=48000', '-ac', '6',
            '-frames:a', '4', '-c:a', 'eac3', '-b:a', '640k', '-dialnorm', '-20', media, timeout=30)
        elementary = subprocess.check_output(
            [ffmpeg, '-v', 'error', '-i', media, '-c:a', 'copy', '-f', 'eac3', '-'], timeout=30)
        check_bed(player, elementary)
        os.environ['PATH'] = os.pathsep.join(map(str, [system / 'System32', system]))
        # mpv formats every choice default here, including options playback never queries.
        options = subprocess.check_output(
            [player / 'mpv.exe', '--no-config', '--no-load-scripts', '--list-options'],
            cwd=tmp, stdin=subprocess.DEVNULL, creationflags=subprocess.CREATE_NO_WINDOW, timeout=30)
        require(re.search(rb'--ad-joc-rosella-filterbank\s+.*\(default: (?:1|public)\)', options),
                'Expected the public Rosella filterbank as the ad_joc default')
        require(re.search(rb'--ad-joc-dialnorm\s+Flag \(default: no\)', options),
                'Expected JOC Dialnorm to default to off')
        require(re.search(rb'--ad-joc-force-ajoc-mode\s+Flag \(default: no\)', options),
                'Expected A-JOC to follow object binaural modes by default')
        require((b'--ad-joc-ims-bands' in options) == ims,
                'Native IMS support does not match the selected dependencies')
        plugin = player.parent / 'cplugin/scripts/joc_mpv.dll'
        log = tmp / 'plugin.log'
        plugin_opts = f'joc-dialnorm=yes,joc-pcm=yes,joc-force-ajoc-mode=yes,joc-log={log.as_posix()}'
        # Some launchers pass the surrounding double quotes through to argv.
        config = tmp / 'player settings.conf'
        config.write_text('ad=joc\nad-joc-binaural=no\nad-joc-pcm=yes\n'
                          'ad-joc-dialnorm=yes\nad-joc-force-ajoc-mode=yes\n', encoding='utf-8')
        for mode, args in [
            ('ref', []),
            ('native', [f'--include="{config.resolve()}"']),
            ('plugin', ['--script=' + str(plugin), '--script-opts=' + plugin_opts]),
        ]:
            run(player / 'mpv.exe', '--no-config', '--no-load-scripts', '--vo=null',
                '--no-terminal', '--no-ytdl', '--no-osc',
                '--ao=pcm', '--audio-format=float', '--ao-pcm-file=' + mode + '.wav',
                '--no-resume-playback', '--log-file=' + mode + '.log', *args, media, cwd=tmp, timeout=30,
                stdin=subprocess.DEVNULL, creationflags=subprocess.CREATE_NO_WINDOW)
        require((tmp / 'ref.wav').stat().st_size > 1000, 'Empty PCM output')
        require('carries no JOC metadata' in (tmp / 'native.log').read_text(errors='replace'),
                'Native decoder did not replay the non-JOC packets')
        for mode in ('native', 'plugin'):
            require(compare(tmp / (mode + '.wav'), tmp / 'ref.wav'), f'{mode} fallback changed')
        plugin_log = log.read_text(errors='replace')
        require('is not JOC (no JOC metadata)' in plugin_log and 'takeover' not in plugin_log,
                'Plugin did not leave plain E-AC-3 with mpv')
        require('unknown option joc-' not in plugin_log, 'Plugin rejected a smoke test option')
        print('Four-frame fallback and cplugin probe passed')


def artifact_dir(info):
    cfg = info['runtime']['configuration']
    return Path('experimental') / cfg if info['development'] or cfg != 'Release' else Path('artifacts')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('build', type=Path)
    parser.add_argument('--configuration', default='Release')
    parser.add_argument('--player', action='store_true')
    args = parser.parse_args()
    root = args.build.resolve()
    paths = json.loads((root / 'sources/paths.json').read_text())
    info = json.loads((root / 'sources/build-info.json').read_text())
    libraries, plugin = verify_sdk(root, args.configuration, paths, info)
    stage(root / artifact_dir(info) / 'cplugin',
          [(p, p.name) for p in libraries] + [(plugin, 'scripts/joc_mpv.dll')], info)
    if args.player:
        require(args.configuration == 'Release', 'Player builds require Release SDK')
        build_player(root, paths, info, libraries)


if __name__ == '__main__':
    main()
