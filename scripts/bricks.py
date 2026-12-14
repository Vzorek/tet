#!/usr/bin/env python3
"""The bricks components that Tet builds with. bricks.commit says which commit of bricks.

    scripts/bricks.py pin COMMIT   uses that commit from now on: bricks.commit and the firmwares' manifests; then, where
                                   ESP-IDF's idf.py is on PATH, relock
    scripts/bricks.py relock [DEVICE...]
                                   has the component manager write each lock of devices/ (or of those named) anew, from
                                   its manifest; needs idf.py on PATH and no BRICKS_DIR
    scripts/bricks.py check        fails if a manifest or a lock has another commit
    scripts/bricks.py checkout     puts bricks at that commit, or a link to BRICKS_DIR, into .bricks, for what is not
                                   built by CMake (Studio), and prints where
"""
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parents[1]
commit_file = root / 'bricks.commit'
url = 'https://github.com/haberturdeur/bricks.git'
manifests = [path for pattern in ('idf_component.yml', 'devices/*/main/idf_component.yml') for path in sorted(root.glob(pattern))]
locks = sorted(root.glob('devices/*/dependencies.lock'))
a_commit = re.compile('[0-9a-f]{40}')
# Of every dependency, in a manifest or a lock, that is of bricks.
pinned = re.compile(rf'(?<=git: {re.escape(url)}\n)((?:.*\n)*? +version: "?)([^"\s]*)')


def pin(commit):
    if not a_commit.fullmatch(commit):
        sys.exit('A commit is 40 hexadecimal digits')

    commit_file.write_text(commit + '\n')
    for path in manifests:
        path.write_text(pinned.sub(rf'\g<1>{commit}', path.read_text()))

    if shutil.which('idf.py') and not os.environ.get('BRICKS_DIR'):
        relock([])
    else:
        print('Now relock where ESP-IDF is, without BRICKS_DIR: scripts/bricks.py relock (then commit devices/*/dependencies.lock)')


def relock(names):
    """Writes each firmware's lock anew. `idf.py reconfigure` beside the old lock, or beside the components it fetched
    (managed_components), kept the old commit although the manifest named another, so both go first; the old lock comes
    back if the component manager fails."""
    if os.environ.get('BRICKS_DIR'):
        sys.exit('Unset BRICKS_DIR: with it, the locks would name a checkout on this computer')
    if not shutil.which('idf.py'):
        sys.exit("relock needs ESP-IDF's environment: idf.py on PATH")

    folders = [lock.parent for lock in locks] if not names else [root / 'devices' / name for name in names]
    unknown = [str(folder.relative_to(root)) for folder in folders if not (folder / 'main/idf_component.yml').exists()]
    if unknown:
        sys.exit(f'Not a firmware: {", ".join(unknown)}')

    commit = commit_file.read_text().strip()
    environment = {name: value for name, value in os.environ.items() if name != 'BRICKS_DIR'}
    failed = []
    for folder in folders:
        lock, old = folder / 'dependencies.lock', None
        if lock.exists():
            old = lock.read_bytes()
            lock.unlink()
        shutil.rmtree(folder / 'managed_components', ignore_errors=True)

        with tempfile.TemporaryDirectory(prefix='tet-relock-') as build:
            done = subprocess.run(['idf.py', '-C', folder, '-B', build, f'-DSDKCONFIG={build}/sdkconfig', 'reconfigure'],
                                  env=environment, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        shutil.rmtree(folder / 'managed_components', ignore_errors=True)

        fresh = lock.exists() and {match[2] for match in pinned.finditer(lock.read_text())} == {commit}
        if done.returncode or not fresh:
            failed.append(folder.name)
            print(done.stdout[-4000:], file=sys.stderr)
            if old is not None:
                lock.write_bytes(old)
        else:
            print(f'{folder.relative_to(root)}/dependencies.lock: bricks {commit}')

    if failed:
        sys.exit(f'Not relocked, the old lock kept: {", ".join(failed)}')


def check():
    commit = commit_file.read_text().strip()
    wrong = [str(path.relative_to(root)) for path in manifests + locks if {match[2] for match in pinned.finditer(path.read_text())} != {commit}]
    if wrong:
        sys.exit(f'bricks.commit says {commit}, unlike {", ".join(wrong)}')


def git(folder, *arguments):
    return subprocess.run(['git', '-C', folder, *arguments], stdout=subprocess.PIPE, text=True)


def checkout():
    commit, folder, local = commit_file.read_text().strip(), root / '.bricks', os.environ.get('BRICKS_DIR')
    if local:
        if folder.is_symlink() or not folder.exists():
            folder.unlink(missing_ok=True)
        else:
            shutil.rmtree(folder)
        folder.symlink_to(pathlib.Path(local).resolve())
        return folder

    if folder.is_symlink():
        folder.unlink()

    if not folder.exists():
        subprocess.run(['git', 'init', '-q', folder], check=True)

    if git(folder, 'rev-parse', '-q', '--verify', 'HEAD').stdout.strip() != commit:
        if git(folder, 'fetch', '-q', '--depth', '1', url, commit).returncode and git(folder, 'fetch', '-q', url).returncode:
            sys.exit('bricks cannot be fetched; a checkout of it can be given as BRICKS_DIR')
        if git(folder, '-c', 'advice.detachedHead=false', 'checkout', '-q', '--force', commit).returncode:
            sys.exit(f'bricks has no commit {commit}')

    return folder


if __name__ == '__main__':
    match sys.argv[1:]:
        case ['pin', commit]: pin(commit)
        case ['relock', *names]: relock(names)
        case ['check']: check()
        case ['checkout']: print(checkout())
        case _: sys.exit(__doc__)
