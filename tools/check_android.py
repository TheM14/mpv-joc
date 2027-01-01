"""Verify AArch64 binaries, including the copies actually embedded in the APK."""
import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

sys.path.insert(0, str(Path(__file__).parent))
from deps import LOCK, sha

DEKO = {'libdekophony_' + mod + '.so' for mod in LOCK['dekophony']['modules']}
SDK = DEKO | {'libmpv_joc_eac3.so'}
REQUIRED = SDK | {'lib' + lib + '.so' for lib in (
    'mpv', 'player', 'avcodec', 'avdevice', 'avfilter', 'avformat', 'avutil',
    'swresample', 'swscale', 'c++_shared')}
ADAPTER_API = {'joc_ac4_open', 'joc_ac4_open_packets', 'joc_ac4_feed', 'joc_ac4_read', 'joc_ac4_indexed',
               'joc_ac4_close', 'joc_map_speakers'}


def verify_adapter(readelf, path, *, imports):
    # Check the dynamic symbols, which survive Gradle stripping the APK libraries.
    table = subprocess.check_output([readelf, '--dyn-syms', '--wide', path], text=True)
    names = set()
    for line in table.splitlines():
        fields = line.split()
        if len(fields) >= 8 and fields[4] == 'GLOBAL' and (fields[6] == 'UND') == imports:
            names.add(fields[7])
    required = ADAPTER_API
    if not imports:
        required = required | {'joc_ims_open', 'joc_ims_feed', 'joc_ims_read', 'joc_ims_count', 'joc_ims_close'}
    missing = required - names
    if missing:
        kind = 'imports' if imports else 'exports'
        raise ValueError(f'{path.name} missing adapter {kind}: {sorted(missing)}')


def validate(ndk, folder, core_only=False):
    readelf = next((ndk / 'toolchains/llvm/prebuilt').glob('*/bin/llvm-readelf*'))
    system = json.loads((ndk / 'meta/system_libs.json').read_text())
    files = {p.name: p for p in folder.glob('*.so')}
    expected = SDK if core_only else REQUIRED
    if set(files) != expected:
        raise ValueError(f'Unexpected or missing libraries: {set(files) ^ expected}')
    graph = {}
    for name, path in files.items():
        data = subprocess.check_output([readelf, '-h', '-d', path], text=True)
        if not re.search(r'Machine:\s+AArch64', data):
            raise ValueError(f'{name}: expected AArch64')
        graph[name] = set(re.findall(r'\(NEEDED\).*?\[(.*?)\]', data))
        for dep in graph[name]:
            if core_only and dep == 'libc++_shared.so':
                continue
            if dep not in files and int(system.get(dep, 999)) > 23:
                raise ValueError(f'{name} requires unavailable {dep}')
    core = 'libdekophony_core.so'
    if not DEKO - {core} <= graph[core]:
        raise ValueError('Dekophony core is missing module links')
    if not core_only and (not {core, 'libmpv_joc_eac3.so'} <= graph['libmpv.so'] or
                          'libmpv.so' not in graph['libplayer.so']):
        raise ValueError('Incomplete player -> mpv -> Dekophony linkage')
    verify_adapter(readelf, files['libmpv_joc_eac3.so'], imports=False)
    if not core_only:
        verify_adapter(readelf, files['libmpv.so'], imports=True)
        print('Verified libmpv speaker map and AC-4 adapter linkage')
    print(f'Validated {len(files)} arm64-v8a libraries in {folder}')
    return files


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('ndk', type=Path)
    parser.add_argument('source', type=Path)
    parser.add_argument('--stage', type=Path)
    parser.add_argument('--core-only', action='store_true')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        folder = args.source
        if args.source.is_file():
            with zipfile.ZipFile(args.source) as apk:
                for entry in apk.namelist():
                    if entry.startswith('lib/') and entry.endswith('.so'):
                        if not entry.startswith('lib/arm64-v8a/'):
                            raise ValueError(f'Unexpected ABI: {entry}')
                        apk.extract(entry, tmp)
            folder = Path(tmp) / 'lib/arm64-v8a'
        files = validate(args.ndk, folder, args.core_only)
        if args.stage:
            if args.core_only:
                parser.error('staging requires the full runtime')
            info = json.loads((args.stage.parents[1] / 'build-info.json').read_text())
            if info.get('ac4ims', {}).get('commit') != LOCK['ac4ims']['commit']:
                raise ValueError('Unexpected AC-4-IMS-Deko revision')
            if info.get('ac4ajoc', {}).get('commit') != LOCK['ac4ajoc']['commit']:
                raise ValueError('Unexpected A-JOC revision')
            args.stage.mkdir(parents=True)
            if args.source.is_file():
                files = {args.source.name: args.source}
            info['files'] = {name: sha(path) for name, path in files.items()}
            for name, path in files.items():
                shutil.copyfile(path, args.stage / name)
            (args.stage / 'build-info.json').write_text(json.dumps(info, indent=2) + '\n')


if __name__ == '__main__':
    main()
