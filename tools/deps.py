"""Prepare private sources and write build provenance. Requires Python >= 3.11."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.parse
import urllib.request
import zipfile

ROOT = Path(__file__).resolve().parents[1]
LOCK = json.loads((ROOT / 'deps.lock.json').read_text())
PATCH = ROOT / 'fork/tools/apply_edits.py'


def sha(path):
    with path.open('rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


def tree_hash(root):
    digest = hashlib.sha256()
    for file in sorted(root.rglob('*')):
        if file.is_file():
            digest.update(file.relative_to(root).as_posix().encode() + b'\0')
            digest.update(bytes.fromhex(sha(file)))
    return digest.hexdigest()


def git(directory, *args):
    return subprocess.check_output(['git', '-C', directory, *args], text=True).strip()


def checkout(target, spec):
    target.mkdir(parents=True)
    if not re.fullmatch('[0-9a-f]{40}', spec['commit']):
        raise ValueError(f'Malformed commit ID for {target.name}')
    git(target, 'init', '-q')
    git(target, 'config', 'core.autocrlf', 'false')
    git(target, 'remote', 'add', 'origin', spec['source'])
    git(target, 'fetch', '-q', '--depth=1', 'origin', spec['commit'])
    git(target, 'checkout', '-q', '--detach', 'FETCH_HEAD')
    head = git(target, 'rev-parse', 'HEAD')
    if head != spec['commit']:
        raise ValueError(f'{target.name}: unexpected commit {head}')
    if (target / '.gitmodules').is_file():
        git(target, 'submodule', 'update', '--init', '--recursive', '--depth=1')
    return head


def download(source, target, expected=None):
    with urllib.request.urlopen(source, timeout=120) as src, target.open('wb') as dst:
        shutil.copyfileobj(src, dst)
    if expected is not None and sha(target) != expected:
        raise ValueError(f'Checksum mismatch for {source}')


def android_archives(scripts):
    # Versioned release tarballs still need a digest. Never pipe an unchecked
    # HTTP response into tar, even for a version in upstream depinfo.sh.
    for name, spec in LOCK['android']['archives'].items():
        with tempfile.TemporaryDirectory(dir=scripts) as tmp:
            tarball = Path(tmp) / 'archive'
            download(spec['source'], tarball, spec['sha256'])
            tree = Path(tmp) / 'tree'
            with tarfile.open(tarball) as archive:
                archive.extractall(tree, filter='data')
            source, = tree.iterdir()
            source.rename(scripts / 'deps' / name)


def unpack(cache, tmp, spec):
    commit = spec['commit']
    if not re.fullmatch('[0-9a-f]{40}', commit):
        raise ValueError('Expected a full commit ID')
    repo = spec['source'].removeprefix('https://github.com/')
    # A development ref has no reviewed digest. Resolve its full SHA, download
    # afresh and never put the unreviewed archive into the locked cache.
    if 'development_ref' in spec:
        cache = tmp
    archive = cache / (commit + '.zip')
    if not archive.exists() or sha(archive) != spec['zip_sha256']:
        part = tmp / 'download.zip'
        url = f'https://codeload.github.com/{repo}/zip/{commit}'
        download(url, part, spec.get('zip_sha256'))
        if 'development_ref' in spec:
            spec['zip_sha256'] = sha(part)
        part.replace(archive)
    with zipfile.ZipFile(archive) as z:
        if z.comment != commit.encode():
            raise ValueError(f'{repo}: wrong archive commit')
        for entry in z.infolist():
            if entry.external_attr >> 28 == 10:
                if not entry.filename.endswith('/app/src/main/jniLibs') or z.read(entry) != b'libs/':
                    raise ValueError(f'Unexpected symlink {entry.filename}')
                if sys.platform != 'win32':
                    (tmp / entry.filename).symlink_to('libs', target_is_directory=True)
                continue
            path = Path(z.extract(entry, tmp))
            if entry.external_attr >> 16 & 0o111:
                path.chmod(0o755)
    return tmp / (repo.split('/')[-1] + '-' + commit)


def prepare(root, name, ref=None):
    spec = LOCK[name].copy()
    with tempfile.TemporaryDirectory(dir=root) as staging:
        tmp = Path(staging)
        if ref:
            repo = spec['source'].removeprefix('https://github.com/')
            url = f'https://api.github.com/repos/{repo}/commits/{urllib.parse.quote(ref, safe="")}'
            with urllib.request.urlopen(url, timeout=60) as response:
                head = json.load(response)['sha']
            spec = dict(source=spec['source'], commit=head, development_ref=ref)
        source = unpack(root, tmp, spec)
        if name == 'mpv':
            version = (source / 'MPV_VERSION').read_text().strip()
            if not ref and 'v' + version != spec['version']:
                raise ValueError('mpv version mismatch')
            for i in range(2):
                subprocess.run([sys.executable, '-I', PATCH, source], check=True)
                fingerprint = tree_hash(source)
                if i and fingerprint != spec['tree']:
                    raise ValueError('mpv patch is not idempotent')
                spec['tree'] = fingerprint
        elif name == 'ac4ajoc':
            header = (source / 'include/dekophony_ac4_version.h').read_text()
            if f'DEKOPHONY_AC4_VERSION_STRING "{spec["version"][1:]}"' not in header:
                raise ValueError('Dekophony AC-4 A-JOC version mismatch')
            api = (source / 'module/ac4_ajoc_decoder/include/dekophony_ac4_ajoc.h').read_text()
            if f'#define DEKOPHONY_AC4_AJOC_ABI_VERSION {spec["abi"]}u' not in api:
                raise ValueError('Dekophony AC-4 A-JOC ABI mismatch')
        elif name == 'ac4ims':
            header = (source / 'include/ac4ims/version.h').read_text()
            if f'version[] = "{spec["version"][1:]}"' not in header:
                raise ValueError('AC-4-IMS-Deko version mismatch')
        else:
            header = (source / 'include/dekophony_version.h').read_text()
            if f'DEKOPHONY_VERSION_STRING "{spec["version"][1:]}"' not in header:
                raise ValueError('Dekophony version mismatch')
            api = (source / 'include/dekophony_core.h').read_text()
            if f'#define DEKOPHONY_ABI_VERSION {spec["abi"]}u' not in api:
                raise ValueError('Dekophony ABI mismatch')
        if name != 'mpv':
            spec['tree'] = tree_hash(source)
        target = root / (name + '-' + spec['tree'][:16])
        if target.exists():
            if tree_hash(target) != spec['tree']:
                raise ValueError(f'Modified sources in {target}. Use a clean build directory.')
        else:
            source.rename(target)
        return target, spec


def decoder_source(root, name, override):
    if not override:
        return prepare(root, name)
    path = override.resolve(strict=True)
    return path, dict(development=True, commit=git(path, 'rev-parse', 'HEAD'),
                      dirty=bool(git(path, 'status', '--porcelain')))


def android_setup(root, mpv):
    android = root / 'android'
    with tempfile.TemporaryDirectory(dir=root) as staging:
        unpack(root, Path(staging), LOCK['android']).rename(android)
    wrapper = android / 'gradle/wrapper/gradle-wrapper.properties'
    with wrapper.open('a') as f:
        f.write('\ndistributionSha256Sum=' + LOCK['android']['gradle_sha256'] + '\n')
    scripts = android / 'buildscripts'
    versions = (scripts / 'include/depinfo.sh').read_text()
    ffmpeg = LOCK['android']['dependencies']['ffmpeg']['version']
    if f'v_ci_ffmpeg={ffmpeg}' not in versions.splitlines():
        raise ValueError('Review the mpv-android FFmpeg pin')
    shutil.copytree(mpv, scripts / 'deps/mpv')
    path = scripts / 'scripts/mpv.sh'
    content = path.read_text()
    anchor = '-Dmanpage-build=disabled'
    if content.count(anchor) != 1:
        raise ValueError('mpv-android: review Meson arguments')
    path.write_text(content.replace(anchor, anchor +
                    ' -Dgpl=false -Ddekophony-dir="$prefix_dir" --wrap-mode=nodownload'))


def main():
    cli = argparse.ArgumentParser()
    cli.add_argument('root', type=Path)
    cli.add_argument('--mpv-ref', help='development builds only')
    cli.add_argument('--dekophony-source', type=Path, help='development builds only')
    cli.add_argument('--with-ajoc', action='store_true', help='prepare the optional AC-4 A-JOC module')
    ims = cli.add_mutually_exclusive_group()
    ims.add_argument('--ac4ims-source', type=Path, help='development builds only')
    ims.add_argument('--without-ims', action='store_true')
    cli.add_argument('--android', action='store_true')
    cli.add_argument('--android-deps', action='store_true')
    args = cli.parse_args()
    root = args.root.resolve()
    root.mkdir(parents=True, exist_ok=True)
    if args.android_deps:
        scripts = root / 'android/buildscripts'
        gas = LOCK['android']['gas_preprocessor']
        target = scripts / 'sdk/bin/gas-preprocessor.pl'
        target.parent.mkdir(exist_ok=True, parents=True)
        download(gas['source'], target, gas['sha256'])
        target.chmod(0o755)
        android_archives(scripts)
        for name, spec in LOCK['android']['dependencies'].items():
            checkout(scripts / 'deps' / name, spec)
        return
    mpv, mpv_spec = prepare(root, 'mpv', args.mpv_ref)
    deko, deko_spec = decoder_source(root, 'dekophony', args.dekophony_source)
    paths = {'mpv': mpv.as_posix(), 'dekophony': deko.as_posix()}
    record = {
        'mpv-joc': dict(commit=git(ROOT, 'rev-parse', 'HEAD'),
                        dirty=bool(git(ROOT, 'status', '--porcelain'))),
        'mpv': mpv_spec, 'dekophony': deko_spec,
        'patch_sha256': sha(PATCH),
        'development': bool(args.dekophony_source or args.ac4ims_source or args.mpv_ref),
        'lock_sha256': sha(ROOT / 'deps.lock.json')
    }
    if args.android:
        android_setup(root, mpv)
        record['android'] = LOCK['android']
    if args.with_ajoc:
        ajoc, record['ac4ajoc'] = prepare(root, 'ac4ajoc')
        paths['ac4ajoc'] = ajoc.as_posix()
    if not args.without_ims:
        ac4ims, record['ac4ims'] = decoder_source(root, 'ac4ims', args.ac4ims_source)
        paths['ac4ims'] = ac4ims.as_posix()
    (root / 'build-info.json').write_text(json.dumps(record, indent=2) + '\n')
    (root / 'paths.json').write_text(json.dumps(paths))
    print(json.dumps(record, indent=2))


if __name__ == '__main__':
    main()
