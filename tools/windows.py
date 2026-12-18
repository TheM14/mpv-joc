"""Build the native player, check the SDK and stage only Windows runtime files."""
import argparse
import ctypes
import json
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
    smoke(root, output, bindir / 'ffmpeg.exe', system)


def smoke(root, player, ffmpeg, system):
    # A four-frame non-JOC stream used to lose pending packets and EOF while
    # switching to ad_lavc. Check both the child decoder and the plugin probe.
    with tempfile.TemporaryDirectory(dir=root) as tmp:
        tmp = Path(tmp)
        media = tmp / 'plain.mp4'
        run(ffmpeg, '-v', 'error', '-f', 'lavfi', '-i', 'sine=sample_rate=48000', '-ac', '6',
            '-frames:a', '4', '-c:a', 'eac3', media, timeout=30)
        os.environ['PATH'] = os.pathsep.join(map(str, [system / 'System32', system]))
        # mpv formats every choice default here, including options playback never queries.
        options = subprocess.check_output(
            [player / 'mpv.exe', '--no-config', '--no-load-scripts', '--list-options'],
            cwd=tmp, stdin=subprocess.DEVNULL, creationflags=subprocess.CREATE_NO_WINDOW, timeout=30)
        require(re.search(rb'--ad-joc-rosella-filterbank\s+.*\(default: (?:1|public)\)', options),
                'Expected the public Rosella filterbank as the ad_joc default')
        plugin = player.parent / 'cplugin/scripts/joc_mpv.dll'
        log = tmp / 'plugin.log'
        for mode, args in [('ref', []), ('native', ['--ad=joc', '--ad-joc-binaural=no']),
                           ('plugin', ['--script=' + str(plugin),
                            f'--script-opts=joc-log={log.as_posix()},joc-ffmpeg={ffmpeg.as_posix()}'])]:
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
        require('not JOC' in log.read_text(errors='replace'), 'Plugin did not probe the track')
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
