#!/usr/bin/env python3
"""Check one leased board running the north-station TET hardware-test image.

Appends 20 input events, reboots, then verifies journal replay. Does not erase
partitions or checkpoint/dispose existing records. Claim with benchd first and
pass only the console path returned by that current lease.
"""
import argparse
import json
import pathlib
import re
import time

import serial


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', required=True)
    parser.add_argument('--phase', choices=['input', 'recover'], required=True)
    parser.add_argument('--evidence', type=pathlib.Path, required=True)
    args = parser.parse_args()
    args.evidence.mkdir(parents=True, exist_ok=True)
    transcript = []
    expected_file = args.evidence / 'expected.json'
    if args.phase == 'input' and expected_file.exists():
        raise RuntimeError('use a new evidence directory for each run')

    try:
        with serial.Serial(args.port, 115200, timeout=0.1) as board:
            def command(text):
                board.write(text.encode())
                board.flush()
                output = ''
                deadline = time.monotonic() + 1
                while time.monotonic() < deadline:
                    output += board.read(4096).decode(errors='replace')
                transcript.append(output)
                print(output, end='', flush=True)
                return output

            if 'TET ISOLATED' not in command('d'):
                raise RuntimeError('board did not acknowledge isolation')
            status = command('s')
            match = re.search(r'TET STATUS id=north-station .*? seq=(\d+) .*? replay=(\d+)', status)
            if not match:
                raise RuntimeError('no north-station status from firmware')
            sequence, replay = map(int, match.groups())
            if args.phase == 'input':
                count = 20
                for index in range(count):
                    status = command('p')
                    if 'TET PRESS' not in status or f' seq={sequence + index + 1} ' not in status:
                        raise RuntimeError('input was not journalled exactly once')
                expected_file.write_text(json.dumps({'sequence': sequence + count, 'minimum_replay': count}))
                board.write(b'r')
                board.flush()
            else:
                expected = json.loads(expected_file.read_text())
                if sequence != expected['sequence'] or replay < expected['minimum_replay']:
                    raise RuntimeError('journal replay did not restore the input events')
        print(f'BOARD CHECK PASSED: {args.phase}')
    finally:
        (args.evidence / f'{args.phase}.txt').write_text(''.join(transcript))


if __name__ == '__main__':
    main()
