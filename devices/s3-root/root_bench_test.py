#!/usr/bin/env python3
"""An s3-root alone, chosen as root, so a full root: boot, memory, a game with a full root in the default mode
(full-charging), its journal across a restart and a crash, and a game under
`corrections: "liveCorrections"` (timers) whose history is archived in `tet_archive`, across
a restart and a crash. Destroys what is on the board. See devices/README.md.

    benchd lease soc=esp32s3 psram=octal --ttl 20m \\
        -- python root_bench_test.py <s3-root build dir> <full-charging package dir> <timers package dir> \\
           <output dir> [--no-flash]

The firmware is the bench's, built with `-DTET_BENCH=ON` (low radio power); flashing refuses any other (bench.py).
The package dirs are the output of `game-build-cli.js --project games/<game>/tsconfig.json`.
"""
import csv
import json
import pathlib
import subprocess
import sys
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from bench import Bench, leased_boards, make_log, setup  # noqa: E402

build, charging_dir, timers_dir, out_dir = sys.argv[1:5]
flash = '--no-flash' not in sys.argv
out = pathlib.Path(out_dir)
out.mkdir(parents=True, exist_ok=True)
log = make_log(out / 'transcript.txt')
results, measured = [], {}
charging = (pathlib.Path(charging_dir) / 'package.bin').read_bytes()
timers = (pathlib.Path(timers_dir) / 'package.bin').read_bytes()


def check(name, condition, detail=''):
    results.append((name, bool(condition), str(detail)))
    log(f'CHECK {name}: {condition} {detail}')
    print(('ok   ' if condition else 'FAIL '), name, detail if not condition else '', flush=True)


def measure(name, value):
    measured[name] = value
    log(f'MEASURE {name}: {value}')
    print('     ', name, '=', value, flush=True)


boards = leased_boards(log)
assert len(boards) == 1, 'one board'
root = boards[0]
bench = Bench(boards, log)
wait, command, status = bench.wait, bench.command, bench.status


def shown():
    return json.loads(root.output) if root.output and root.output != 'null' else None


def shows(**values):
    output = shown()
    return output is not None and all(output.get(k) == v for k, v in values.items())


def boot_lines(since):
    return [line for stamp, line in root.stamped if stamp >= since]


def memory(name):
    s = status(root)
    measure(f'memory {name}', {k: s[k] for k in ('heap', 'minheap', 'block', 'internal', 'mininternal', 'psram')})
    measure(f'journal {name} (records/bytes)', s['journal'])
    measure(f'archive {name} (used/total, files/bytes)', (s['archive'], s['archived']))
    return s


def erase_tet():
    """Erases what an earlier run left without flashing: the firmware never erases its failure log (the last run's
    refused "liveCorrections" game is in it), only a PC does, and the journal would load that game again at boot."""
    rows = list(csv.reader(line for line in open(pathlib.Path(__file__).parent / 'partitions.csv')
                           if not line.startswith('#')))
    for row in rows:
        if not row[0].startswith('tet_'):
            continue
        result = subprocess.run([sys.executable, '-m', 'esptool', '--chip', 'esp32s3', '--port', root.path, '--before',
                                 'default-reset', '--after', 'hard-reset', 'erase-region', row[3], row[4]],
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        log(f'erasing {row[0]} -> {result.returncode}')
        assert result.returncode == 0, result.stdout[-2000:]


def archive_files(archived):
    """`archived=<files>/<bytes>B` as (files, bytes): a replay may append to an archive file, never shorten one."""
    count, size = archived.rstrip('B').split('/')
    return int(count), int(size)


def restart_and_replay(text, game='full-charging'):
    """Restart the root mid-run: it replays its journal and shows the same state, paused."""
    before = shown()
    records = status(root)['journal']
    files = status(root)['archived']
    began = time.monotonic()
    root.output = None
    bench.restart(root, text)
    ready = next((stamp for stamp, line in root.stamped if stamp >= began and line.startswith('TET READY')), None)
    back = wait(until=lambda: shown() is not None, limit=30)
    check(f'the root comes back after a {text} ({game})', back)
    measure(f'seconds from the {text} ({game}) command to TET READY', round(ready - began, 2) if ready else None)
    measure(f'seconds from the {text} ({game}) command to the replayed output', round(time.monotonic() - began, 2))
    check(f'the state survives a {text} ({game})', shown() == dict(before, paused=True), (before, shown()))
    journal = status(root)['journal']
    check(f'the journal survives a {text} ({game})', journal == records, (records, journal))
    archived = status(root)['archived']
    check(f'the archive survives a {text} ({game})', archive_files(archived) >= archive_files(files), (files, archived))
    check(f'no LASTFAIL after a {text} ({game})', not any(line.startswith('TET LASTFAIL') for line in boot_lines(began)))
    mounted = [line for line in boot_lines(began) if line.startswith('TET ARCHIVE')]
    measure(f'archive mount after a {text} ({game})', mounted)


def run():
    # 1. Flash and boot
    if flash:
        root.flash(build, erase=True, chip='esp32s3', flash_size='16MB', image='s3-root.bin',
                   before='default-reset')
    else:
        erase_tet()
    root.open()
    wait(4)
    since = time.monotonic()
    bench.restart(root)
    wait(1)
    lines = boot_lines(since)
    log(f'boot lines {lines}')
    ready = [line for line in lines if line.startswith('TET READY')]
    check('TET READY', ready, lines)
    psram = int(ready[0].split('psram=')[1].split()[0]) if ready else 0
    measure('PSRAM bytes found', psram)
    check('8 MiB PSRAM', psram == 8 * 1024 * 1024, psram)
    check('boots without a failure', not any(line.startswith(('TET LASTFAIL', 'TET FAILURES FULL', 'TET FAIL boot'))
                                             for line in lines), lines)
    check('an empty failure log', command(root, 'failures') == 0)
    check('the archive is mounted', any(line.startswith('TET ARCHIVE mounted') for line in lines), lines)
    measure('archive mount at boot', [line for line in lines if line.startswith('TET ARCHIVE')])
    # Hear only itself: other bench boards may be playing their own games in radio range.
    root.mac = int(status(root)['mac'], 16)
    if flash:
        check('an erased board is a device until chosen as root', status(root)['root'] == 0)
    command(root, f'hear {root.mac:x}')
    bench.restart(root, 'wipe')
    command(root, 'root 1')
    command(root, 'class game')
    bench.restart(root)
    s = memory('after boot, blank')
    check('blank, root', s['items'] == 0 and s['seq'] == 0 and s['root'] == 1, s)

    # 2. A game with a full root, default mode
    began = time.monotonic()
    game = bench.put(root, charging)
    first = bench.put(root, setup('bench', 1, 'full-charging', []))
    measure('package bytes', len(charging))
    measure('seconds to store package and setup', round(time.monotonic() - began, 2))
    began = time.monotonic()
    session = command(root, f'create {first & 0xffff:x}')
    check('the root shows its part, paused', wait(until=lambda: shows(paused=True, storms=0), limit=30), root.output)
    measure('seconds from create to the root showing its part', round(time.monotonic() - began, 2))
    s = memory('after load')
    check('the session is loaded', s['session'] == f'{session:08x}' and s['error'] == 'none', s)
    # Organizer buttons work while paused (docs/architecture.md): this storm counts.
    check('an organizer input before the start is an event', command(root, 'in tap') == 1)
    began = time.monotonic()
    command(root, 'start')
    check('the start reaches the root', wait(until=lambda: shows(paused=False), limit=10), root.output)
    measure('seconds for a start', round(time.monotonic() - began, 2))
    taps = 40
    began = time.monotonic()
    for _ in range(taps):
        command(root, 'in tap')
    storms = taps + 1
    check(f'{taps} warns became storms', wait(until=lambda: shows(storms=storms), limit=20), root.output)
    measure(f'seconds for {taps} taps (each a console round trip)', round(time.monotonic() - began, 2))
    s = memory(f'after {taps} storms')
    check('no warning or error', s['warning'] == '' and s['error'] == 'none', s)

    # 3. The journal survives a restart and a crash; the game goes on after a start
    restart_and_replay('restart')
    command(root, 'start')
    check('it plays on', command(root, 'in tap') == 1 and wait(until=lambda: shows(storms=storms + 1), limit=10),
          root.output)
    restart_and_replay('crash')
    command(root, 'start')
    check('it plays on after a crash', command(root, 'in tap') == 1 and
          wait(until=lambda: shows(storms=storms + 2), limit=10), root.output)
    memory('after replays')

    # 4. A game under corrections "liveCorrections": the root's own owner history is archived on LittleFS (tet_archive)
    began = time.monotonic()
    bench.restart(root, 'wipe')
    measure('archive mount after a wipe (formats it)', [line for line in boot_lines(began)
                                                        if line.startswith('TET ARCHIVE')])
    command(root, 'class game')
    bench.restart(root)
    began = time.monotonic()
    bench.put(root, timers)
    third = bench.put(root, setup('bench', 1, 'timers', []))
    session = command(root, f'create {third & 0xffff:x}')
    check('an "liveCorrections" game loads', wait(until=lambda: shows(paused=True, opened=0), limit=30), root.output)
    measure('seconds from storing timers to the root showing its part', round(time.monotonic() - began, 2))
    s = memory('after loading an "liveCorrections" game')
    check('the "liveCorrections" session is loaded', s['session'] == f'{session:08x}' and s['error'] == 'none', s)
    command(root, 'start')
    check('the "liveCorrections" game starts', wait(until=lambda: shows(paused=False), limit=10), root.output)
    wait(11)  # The door opens once the run has been running ten seconds.
    began = time.monotonic()
    command(root, 'in tap')
    check('the door opens', wait(until=lambda: shows(opened=1), limit=10), root.output)
    measure('seconds from a tap to the root showing it', round(time.monotonic() - began, 2))
    s = memory('after an "liveCorrections" event')
    check('the root\'s history is a file in the archive', s['archived'] != '0/0B', s['archived'])
    restart_and_replay('restart', 'timers')
    restart_and_replay('crash', 'timers')
    command(root, 'start')
    check('the "liveCorrections" game plays on', wait(until=lambda: shows(paused=False, opened=1), limit=10) and
          status(root)['error'] == 'none', root.output)
    memory('after "liveCorrections" replays')
    log(f'game {game:x}')


error = None
try:
    run()
except BaseException as e:  # The results so far must be kept.
    error = e
    print('STOPPED', type(e).__name__, e, flush=True)
    log(f'STOPPED {type(e).__name__} {e}')
log(f'FAILS {root.fails}')
(out / 'results.json').write_text(json.dumps({'results': results, 'measured': measured, 'fails': root.fails,
                                              'error': repr(error) if error else None}, indent=1))
failed = [r for r in results if not r[1]]
print(f'{len(results) - len(failed)} of {len(results)} checks passed;', 'firmware failures:', root.fails, flush=True)
sys.exit(1 if failed or error else 0)
