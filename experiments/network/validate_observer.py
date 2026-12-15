#!/usr/bin/env python3
"""Run paired observer on/off trials and compare the simulator's independent outputs byte-for-byte."""
import argparse
import csv
import hashlib
from pathlib import Path
import subprocess


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--exe', type=Path, required=True)
    ap.add_argument('--packages', type=Path, required=True)
    ap.add_argument('--out', type=Path, required=True)
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    binary_hash = digest(args.exe)
    settings = {
        'propagation': ['--scenario', 'propagation', '--layout', 'line', '--devices', '10', '--duration-s', '12'],
        'scale': ['--scenario', 'scale', '--load', 'burst', '--devices', '25', '--duration-s', '15'],
    }
    rows = []
    for name, setup in settings.items():
        dirs = {}
        for mode in ('on', 'off'):
            out = args.out / f'{name}-{mode}'
            if out.exists():
                raise SystemExit(f'Output already exists: {out}')
            subprocess.run([str(args.exe.resolve()), *setup, '--seed', '137', '--observer', mode,
                            '--packages', str(args.packages.resolve()), '--out', str(out)], check=True)
            dirs[mode] = out
        files = lambda mode: {f.name for f in dirs[mode].glob('*.csv')
                              if f.name != 'config.csv' and not f.name.startswith('radio_')}
        if files('on') != files('off') or not {'counters.csv','operations.csv'} <= files('on'):
            raise RuntimeError(f'{name} has differing or missing artifacts')
        for filename in sorted(files('on')):
            on = digest(dirs['on'] / filename)
            off = digest(dirs['off'] / filename)
            rows.append((name, 137, filename, on, off, int(on == off)))
    with (args.out / 'checksums.csv').open('w', newline='') as stream:
        writer = csv.writer(stream)
        writer.writerow(('scenario','seed','file','sha256_on','sha256_off','equal'))
        writer.writerows(rows)
    if digest(args.exe) != binary_hash:
        raise RuntimeError('Executable changed during validation')
    (args.out / 'executable.sha256').write_text(binary_hash + '  tet_network_eval\n')
    if not all(row[-1] for row in rows):
        raise SystemExit('Observer changed the simulated results; see checksums.csv')


if __name__ == '__main__':
    main()
