"""Build a private UCRT64 prefix from the package database in an MSYS2 release."""
from datetime import date
import os
from pathlib import Path
import re
import subprocess
import tempfile
import urllib.request

from deps import LOCK, download, sha

PACKAGE = 'mingw-w64-ucrt-x86_64-'
TOOLS = ('gcc', 'meson', 'ninja', 'pkgconf', 'libass', 'libplacebo', 'luajit')
REPO = 'https://repo.msys2.org/mingw/ucrt64/'


def unpack_base(cache, dest, release):
    name = f'msys2-base-x86_64-{release:%Y%m%d}.tar.zst'
    archive = cache / name
    url = f'https://github.com/msys2/msys2-installer/releases/download/{release}/{name}'
    with urllib.request.urlopen(url + '.sha256', timeout=60) as response:
        checksum, filename = response.read().decode().split()
    if filename != name or not re.fullmatch('[0-9a-f]{64}', checksum):
        raise ValueError(f'Unexpected MSYS2 release metadata for {name}')
    if not archive.is_file() or sha(archive) != checksum:
        download(url, archive, checksum)
    tar = Path(os.environ['SystemRoot']) / 'System32/tar.exe'
    subprocess.run([tar, '-xf', archive, '-C', dest], check=True)


def install(msys, cache, codecs):
    bin = msys / 'usr/bin'
    env = dict(os.environ, PATH=str(bin) + os.pathsep + os.environ['PATH'],
               MSYSTEM='UCRT64', LC_ALL='C', HOME='/tmp', GNUPGHOME='/etc/pacman.d/gnupg')
    if proxy := urllib.request.getproxies().get('https'):
        env.setdefault('HTTPS_PROXY', proxy)

    def run(tool, *args, check=True):
        subprocess.run([bin / tool, *args], env=env, cwd=msys, check=check)

    # Keep the signed package database shipped with this release. A sync (-y)
    # would switch to the rolling repository and change the resolved versions.
    options = ['--noconfirm', '--needed', '--cachedir', cache.as_posix()]
    try:
        run('bash.exe', '/usr/bin/pacman-key', '--init')
        run('bash.exe', '/usr/bin/pacman-key', '--populate', 'msys2')
        # Install the ABI-compatible codec pair in one transaction.
        urls = [f'{REPO}{PACKAGE}{name}-{version}-any.pkg.tar.zst'
                for name, version in codecs.items()]
        run('pacman.exe', '-U', *options, *urls)
        run('pacman.exe', '-S', *options, *(PACKAGE + name for name in TOOLS))
    finally:
        run('gpgconf.exe', '--kill', 'gpg-agent', check=False)


def provision(root):
    spec = LOCK['ucrt64']
    release = date.fromisoformat(spec['msys2'])
    codecs = {name: spec[name] for name in ('ffmpeg', 'x265')}
    if not all(re.fullmatch(r'[0-9.]+-[0-9]+', v) for v in codecs.values()):
        raise ValueError('Expected MSYS2 codec versions including package revision')
    target = root / f"msys-{release:%Y%m%d}-{codecs['ffmpeg']}-{codecs['x265']}"
    if not target.exists():
        cache = root / 'packages'
        cache.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=root) as tmp:
            unpack_base(cache, tmp, release)
            msys = Path(tmp) / 'msys64'
            install(msys, cache, codecs)
            msys.rename(target)

    packages = subprocess.check_output([target / 'usr/bin/pacman.exe', '-Q'], text=True)
    versions = dict(line.removeprefix(PACKAGE).split() for line in packages.splitlines()
                    if line.startswith(PACKAGE))
    if not codecs.items() <= versions.items() or not set(TOOLS) <= versions.keys():
        raise ValueError(f'Incomplete or incompatible UCRT64 installation in {target}')
    return target / 'ucrt64', versions
