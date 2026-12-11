#!/usr/bin/env python3
"""The bricks components that Tet builds with. bricks.commit says which commit of bricks.

    scripts/bricks.py pin COMMIT   uses that commit from now on: bricks.commit and the firmwares' manifests; then
                                   `idf.py reconfigure` in each of devices/ updates its lock
    scripts/bricks.py check        fails if a manifest or a lock has another commit
    scripts/bricks.py checkout     puts bricks at that commit, or a link to BRICKS_DIR, into .bricks, for what is not
                                   built by CMake (Studio, test/storage_faults), and prints where
"""
import os
import pathlib
import re
import shutil
import subprocess
import sys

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

    print('Now have the component manager update the locks: idf.py reconfigure in each of devices/')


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
        case ['check']: check()
        case ['checkout']: print(checkout())
        case _: sys.exit(__doc__)
