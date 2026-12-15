#!/usr/bin/env python3
"""Run every requested treatment and seed in a fresh process and retain failures."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import re
import socket
import subprocess
import time


def digest(path):
    with path.open('rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


def utc():
    return datetime.now(timezone.utc).isoformat()


def write_status(path, data):
    temporary = path.with_suffix('.tmp')
    temporary.write_text(json.dumps(data, indent=2, sort_keys=True) + '\n')
    temporary.replace(path)


def seeds(spec):
    result = []
    for part in spec.split(','):
        ends = list(map(int, part.split('-')))
        if len(ends) not in (1, 2) or ends[-1] < ends[0] or ends[0] <= 0:
            raise ValueError(f'Invalid seed range {part!r}')
        result.extend(range(ends[0], ends[-1] + 1))
    if len(set(result)) != len(result):
        raise ValueError('Duplicate seeds')
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', type=Path, required=True)
    parser.add_argument('--launcher', type=Path, help='optional loader wrapper receiving binary and arguments')
    parser.add_argument('--packages', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--configs', type=Path, nargs='+', required=True)
    parser.add_argument('--case', nargs='+', help='run only the named configuration IDs')
    parser.add_argument('--seeds', default='1-10', help='positive integers/ranges, e.g. 1-10,15')
    parser.add_argument('--jobs', type=int, default=1)
    parser.add_argument('--shards', type=int, default=1)
    parser.add_argument('--shard-index', type=int, default=0)
    parser.add_argument('--wall-timeout', type=int, default=14400, help='per-process wall seconds')
    parser.add_argument('--resume', action='store_true', help='skip successful matching prior runs, retain failures')
    args = parser.parse_args()
    if args.jobs < 1 or args.wall_timeout < 1 or not 0 <= args.shard_index < args.shards:
        parser.error('Invalid jobs, shard or wall-clock limit')
    cases = {}
    for config in args.configs:
        for case in json.loads(config.read_text()):
            name, argv = case['id'], case['args']
            if (not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9._-]*', name) or name in cases
                    or not isinstance(argv, list) or not all(isinstance(a, str) for a in argv)
                    or any(a in {'--seed', '--out', '--packages'} for a in argv)):
                parser.error(f'Invalid or repeated configuration {name!r} in {config}')
            cases[name] = argv
    chosen = args.case or list(cases)
    if set(chosen) - cases.keys() or len(set(chosen)) != len(chosen):
        parser.error('Unknown or repeated --case')
    seed_list = seeds(args.seeds)
    jobs = [(name, seed) for name in chosen for seed in seed_list]
    jobs = jobs[args.shard_index::args.shards]
    # Cover all treatments early while retaining deterministic, disjoint shard assignments.
    jobs.sort(key=lambda pair: pair[1])
    package_dir = args.packages.resolve(strict=True)
    binary = args.binary.resolve(strict=True)
    runner = [str(args.launcher.resolve(strict=True))] if args.launcher else []
    common = dict(binary_sha256=digest(binary), package_sha256=digest(package_dir / 'flag-race/package.bin'))
    root = args.out.resolve()

    def run(job):
        name, seed = job
        directory = root / name / str(seed)
        status_path = directory / 'status.json'
        identity = dict(case=name, seed=seed, arguments=cases[name], **common)
        if directory.exists():
            if args.resume and status_path.exists():
                old = json.loads(status_path.read_text())
                if all(old.get(k) == v for k, v in identity.items()) and old['status'] == 'ok':
                    return True
            print(f'Retaining existing {directory}; choose a fresh output directory to rerun.', flush=True)
            return False
        directory.mkdir(parents=True)
        cmd = [*runner, str(binary), '--packages', str(package_dir), '--out', str(directory),
               '--seed', str(seed), *cases[name]]
        status = dict(identity, command=cmd, hostname=socket.gethostname(),
                      started_utc=utc(), wall_timeout_s=args.wall_timeout, status='running')
        write_status(status_path, status)
        started = time.monotonic()
        try:
            with (directory / 'stdout.log').open('wb') as stdout, (directory / 'stderr.log').open('wb') as stderr:
                result = subprocess.run(cmd, stdout=stdout, stderr=stderr, timeout=args.wall_timeout)
            status['returncode'] = result.returncode
            status['status'] = 'ok' if result.returncode == 0 else 'failed'
        except subprocess.TimeoutExpired:
            status['status'] = 'wall_timeout'
        except OSError as error:
            status.update(status='launch_error', error=str(error))
        status.update(finished_utc=utc(), wall_seconds=round(time.monotonic()-started, 3))
        write_status(status_path, status)
        print(f"{name} {seed} {status['status']} {status['wall_seconds']}s", flush=True)
        return status['status'] == 'ok'

    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        succeeded = list(pool.map(run, jobs))
    return int(not all(succeeded))


if __name__ == '__main__':
    raise SystemExit(main())
