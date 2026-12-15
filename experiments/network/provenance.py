#!/usr/bin/env python3
"""Emit a reproducible manifest for one local build; call immediately before running the grid."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess


def sha(path):
    with path.open('rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


def command(argv, cwd):
    return subprocess.check_output(argv, cwd=cwd, text=True).strip()


def revision(directory):
    git = lambda *args: command(['git', *args], directory)
    return dict(commit=git('rev-parse', 'HEAD'), described=git('describe', '--tags', '--always', '--dirty'),
                tracked_changes=git('status', '--porcelain', '--untracked-files=no').splitlines())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('build', 'bricks', 'ns3-source', 'ns3-prefix', 'mquickjs'):
        parser.add_argument('--' + name, type=Path, required=True)
    args = parser.parse_args()
    base = Path(__file__).resolve().parent
    tet = base.parent.parent
    files = sorted({base / f for f in ('build.sh','CMakeLists.txt','fixture.patch','run_grid.py')} |
                   set((base/'src').glob('*.*')) | set((base/'config').glob('*.json')) |
                   {tet/f for f in ('test/flag_race_schwi_tests.cpp', 'test/support/flag_race_field.hpp',
                                     'test/support/schwi_mesh.hpp','bricks.commit','ts/package-lock.json')})
    output = dict(tet=revision(tet), bricks=revision(args.bricks), ns3=revision(args.ns3_source),
                  mquickjs=revision(args.mquickjs), files={str(f.relative_to(tet)):sha(f) for f in files},
                  artifacts={'tet_network_eval':sha(args.build/'tet_network_eval'),
                             'flag-race/package.bin':sha(args.build/'packages/flag-race/package.bin')},
                  ns3_libraries={p.name:sha(p) for p in sorted(args.ns3_prefix.glob('lib*/libns3*.so*'))},
                  tools={name:command([name, flag], tet).splitlines()[0] for name, flag in
                         [('cmake','--version'),('ninja','--version'),('c++','--version'),
                          ('node','--version'),('npm','--version')]})
    print(json.dumps(output,indent=2,sort_keys=True))


if __name__ == '__main__':
    main()
