"""Check the Dekophony SDK and stage the Windows cplugin runtime."""
import argparse
import ctypes
import json
from pathlib import Path
import shutil
import sys

sys.path.insert(0, str(Path(__file__).parent))
from deps import LOCK, sha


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


def artifact_dir(info):
    cfg = info['runtime']['configuration']
    return Path('experimental') / cfg if info['development'] or cfg != 'Release' else Path('artifacts')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('build', type=Path)
    parser.add_argument('--configuration', default='Release')
    args = parser.parse_args()
    root = args.build.resolve()
    paths = json.loads((root / 'sources/paths.json').read_text())
    info = json.loads((root / 'sources/build-info.json').read_text())
    libraries, plugin = verify_sdk(root, args.configuration, paths, info)
    stage(root / artifact_dir(info) / 'cplugin',
          [(p, p.name) for p in libraries] + [(plugin, 'scripts/joc_mpv.dll')], info)


if __name__ == '__main__':
    main()
