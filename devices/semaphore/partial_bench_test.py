#!/usr/bin/env python3
"""Plays the partial-bench game (ts/games/partial-bench) on three boards: a root and two panels. Destroys what is on
them. See docs/devices.md.

    benchd lease soc=esp32c3 --slot b:soc=esp32c3 --slot c:soc=esp32c3 --ttl 40m \\
        -- python partial_bench_test.py <firmware build dir> <partial-bench package dir> <output dir> [--no-flash]

The firmware is the bench's, built with `-DTET_BENCH=ON` (low radio power); flashing refuses any other (bench.py).
The package dir is the output of `game-build-cli.js --project games/partial-bench/tsconfig.json`.
"""
import json
import pathlib
import statistics
import sys
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from bench import Bench, BoardError, leased_boards, make_log, setup  # noqa: E402

build, package_dir, out_dir = sys.argv[1:4]
flash = '--no-flash' not in sys.argv
out = pathlib.Path(out_dir)
out.mkdir(parents=True, exist_ok=True)
log = make_log(out / 'transcript.txt')
results, measured = [], {}
game = (pathlib.Path(package_dir) / 'package.bin').read_bytes()


def check(name, condition, detail=''):
    results.append((name, bool(condition), str(detail)))
    log(f'CHECK {name}: {condition} {detail}')
    print(('ok   ' if condition else 'FAIL '), name, detail if not condition else '', flush=True)


def measure(name, value):
    measured[name] = value
    log(f'MEASURE {name}: {value}')
    print('     ', name, '=', value, flush=True)


boards = leased_boards(log)
assert len(boards) == 3, 'three boards are needed'
bench = Bench(boards, log)
root, left, right = boards
panels = [left, right]
wait, command, status = bench.wait, bench.command, bench.status


def shown(board):
    return json.loads(board.output) if board.output and board.output != 'null' else None


def shows(board, **values):
    output = shown(board)
    return output is not None and all(output.get(k) == v for k, v in values.items())


def all_show(targets, **values):
    return lambda: all(shows(b, **values) for b in targets)


def reach(board, *others):
    """Let a board hear only the given others. Boards outside this test are never heard."""
    command(board, 'hear ' + ' '.join(f'{other.mac:x}' for other in others or [board]))


def everyone_hears_everyone():
    for board in boards:
        reach(board, *(other for other in boards if other is not board))
        command(board, 'isolate 0')
        command(board, 'loss 0')


def partial(board):
    """The newest `TET PARTIAL` counters a board printed: made, acked, events (timeline events)."""
    for _, line in reversed(board.stamped):
        if line.startswith('TET PARTIAL '):
            values = dict(part.split('=') for part in line.split()[3:])
            return {k: int(v) for k, v in values.items()}
    return None


def first_after(board, since, predicate):
    """Host time of the first line after `since` that satisfies the predicate."""
    for stamp, line in board.stamped:
        if stamp >= since and predicate(line):
            return stamp
    return None


def output_with(**values):
    def matches(line):
        if not line.startswith('TET OUTPUT ') or line.split(' ', 3)[3] == 'null':
            return False
        output = json.loads(line.split(' ', 3)[3])
        return all(output.get(k) == v for k, v in values.items())
    return matches


def boot_lines(board, since):
    return [line for stamp, line in board.stamped if stamp >= since]


def sent_total(s):
    return sum(s['sent'].values())


def frames_per_second(seconds, during=None):
    """Frames each board sent per second over `seconds`, by packet kind, while `during` runs once a second."""
    before = {b.name: status(b) for b in boards}
    began = time.monotonic()
    while time.monotonic() - began < seconds:
        if during:
            during()
        wait(1)
    elapsed = time.monotonic() - began
    after = {b.name: status(b) for b in boards}
    out = {}
    for name in after:
        kinds = {k: after[name]['sent'][k] - before[name]['sent'].get(k, 0) for k in after[name]['sent']}
        out[name] = {'total': round(sum(kinds.values()) / elapsed, 2),
                     'kinds': {k: round(v / elapsed, 2) for k, v in kinds.items() if v}}
    return out, after


def tap_and_time(board, others):
    """One tap: seconds until the board's request is acked, the root counts it, and every panel shows its timeline event."""
    before = shown(board)
    root_before = shown(root)
    expected = {b.name: shown(b)['heard'] + 1 for b in others}
    began = time.monotonic()
    became = command(board, 'in tap')
    made = before['taps'] + 1

    def done():
        counters = partial(board)
        return (counters and counters['acked'] >= counters['made'] and shows(root, rings=root_before['rings'] + 1)
                and all(shows(b, heard=expected[b.name]) for b in others))

    finished = wait(until=done, limit=15)
    ack = first_after(board, began, lambda line: line.startswith('TET PARTIAL ') and
                      int(line.split('acked=')[1].split()[0]) >= int(line.split('made=')[1].split()[0]) and
                      'made=0 ' not in line)
    counted = first_after(root, began, output_with(rings=root_before['rings'] + 1))
    applied = {b.name: first_after(b, began, output_with(heard=expected[b.name])) for b in others}
    own = first_after(board, began, output_with(taps=made))

    def since(stamp):
        return round(stamp - began, 3) if stamp else None

    return {'became': became, 'finished': bool(finished), 'own output': since(own), 'ack': since(ack),
            'root applied': since(counted), 'timeline event': {k: since(v) for k, v in applied.items()}}


def restart_and_compare(board, text):
    """Restart a board mid-run; it must come back with the same state, counters and sequence, nothing resent twice."""
    check(f'all requests are acked before the {text}',
          wait(until=lambda: partial(board)['acked'] == partial(board)['made'], limit=20), partial(board))
    before_output = shown(board)
    before_counters = partial(board)
    root_rings = shown(root)['rings']
    began = time.monotonic()
    board.output = None
    bench.restart(board, text)
    back = wait(until=lambda: shown(board) is not None, limit=30)
    check(f'a panel comes back after a {text}', back)
    measure(f'seconds until a panel shows its state after a {text}', round(time.monotonic() - began, 2))
    wait(2)
    after_output = shown(board)
    check(f'the state survives a {text}', after_output == before_output, (before_output, after_output))
    after_counters = partial(board)
    check(f'requests made and acked survive a {text}', after_counters == before_counters,
          (before_counters, after_counters))
    wait(3)
    check(f'nothing is applied twice after a {text}', shown(root)['rings'] == root_rings, (root_rings, shown(root)))
    lines = boot_lines(board, began)
    check(f'no LASTFAIL after a {text}', not any(line.startswith('TET LASTFAIL') for line in lines))


def run():
    # 1. Flash, boot, the failure log
    if flash:
        for board in boards:
            board.flash(build, erase=True)
    for board in boards:
        board.open()
    wait(4)
    # A board that last ran older firmware may keep a run-control journal this one refuses; it then waits in
    # recovery (`TET FAIL boot`), where only clearlegacy, wipe and restart work.
    for board in boards:
        legacy = [line for line in board.lines if line.startswith('TET FAIL boot')]
        if legacy:
            measure(f'{board.name} boot refused after the upgrade', legacy[0])
            since = time.monotonic()
            board.write('wipe')
            check(f'{board.name} recovers by wipe',
                  wait(until=lambda: any(line.startswith('TET READY') for line in boot_lines(board, since)),
                       limit=30))
    for board in boards:
        board.mac = int(status(board)['mac'], 16)
    # The boot after flashing may print before the port is open: restart once more to see a whole boot.
    for board in boards:
        began = time.monotonic()
        bench.restart(board)
        wait(1)
        lines = boot_lines(board, began)
        log(f'{board.name}: boot lines {lines}')
        check(f'{board.name} boots without a failure', not any(line.startswith(('TET LASTFAIL', 'TET FAILURES FULL',
                                                                                    'TET FAIL boot')) for line in lines),
              lines)
        check(f'{board.name} has an empty failure log', command(board, 'failures') == 0)

    # Each board hears nobody while the boards are wiped, or it would get an old game back from the others.
    for board in boards:
        reach(board)
    for board in boards:
        since = time.monotonic()
        bench.restart(board, 'wipe')
        check(f'{board.name} prints TET READY after a wipe',
              any(line.startswith('TET READY') for line in boot_lines(board, since)))
    command(root, 'root 1')
    command(root, 'class game')
    bench.restart(root)
    for board in panels:
        command(board, 'root 0')
        command(board, 'class panel')
        bench.restart(board)
    states = [status(b) for b in boards]
    check('blank boards', all(s['items'] == 0 and s['seq'] == 0 for s in states), states)
    check('one root', [s['root'] for s in states] == [1, 0, 0])

    # 2. Distribution along a line: root - left - right, so right is two hops from the root. Only the root gives out
    # games, to the devices that hear it straight (docs/sessions.md): right gets the game once it hears the root too.
    reach(root, left)
    reach(left, root, right)
    reach(right, left)
    wait(5)
    game_id = bench.put(root, game)
    measure('package bytes', len(game))
    first = bench.put(root, setup('bench', 1, 'partial-bench', []))
    began = time.monotonic()
    sent_before = {b.name: status(b)['sent'] for b in boards}
    session = command(root, f'create {first & 0xffff:x}')
    arrived = {}

    def has_it(targets):
        def check_all():
            for board in targets:
                if board.name not in arrived and command(board, f'has {game_id:x}'):
                    arrived[board.name] = round(time.monotonic() - began, 2)
            wait(.2)
            return all(board.name in arrived for board in targets)
        return check_all

    check('the game reaches the panel beside the root', wait(until=has_it([left]), limit=60), arrived)
    wait(until=has_it([right]), limit=20)
    check('two hops from the root, the other panel does not get it', right.name not in arrived, arrived)
    reach(root, left, right)
    reach(right, left, root)
    near = time.monotonic()
    check('it gets it once it hears the root', wait(until=has_it([right]), limit=60), arrived)
    measure('seconds until the game arrived (left: from create, right: from hearing the root)',
            {left.name: arrived.get(left.name), right.name: round(time.monotonic() - near, 2)})
    sent_after = {b.name: status(b)['sent'] for b in boards}
    measure('frames sent by kind while it was distributed',
            {n: {k: v - sent_before[n].get(k, 0) for k, v in sent_after[n].items() if v - sent_before[n].get(k, 0)}
             for n in sent_after})
    check('both panels take their parts, paused', wait(until=all_show(panels, paused=True), limit=60))
    measure('seconds until both panels show their part', round(time.monotonic() - began, 2))
    check('every board has the session', all(status(b)['session'] == f'{session:08x}' for b in boards),
          [status(b)['session'] for b in boards])
    check('the root shows its part', shows(root, paused=True, rings=0))
    check('inputs before the start are dropped', command(left, 'in tap') == 0)
    everyone_hears_everyone()
    memory = {b.name: status(b) for b in boards}
    measure('free heap after load', {n: s['heap'] for n, s in memory.items()})
    measure('largest free block after load', {n: s['block'] for n, s in memory.items()})
    measure('smallest free heap since boot', {n: s['minheap'] for n, s in memory.items()})

    # 3. Start and play
    began = time.monotonic()
    command(root, 'start')
    check('the start reaches both panels', wait(until=all_show(panels, paused=False), limit=10))
    measure('seconds for a start', round(time.monotonic() - began, 2))
    wait(2)
    taps = []
    for i in range(10):
        board = panels[i % 2]
        taps.append(tap_and_time(board, panels))
        log(f'tap {i}: {taps[-1]}')
        wait(.5)
    check('every tap became an event', all(t['became'] == 1 for t in taps), taps)
    check('every tap was acked, counted and applied everywhere', all(t['finished'] for t in taps), taps)
    for key in ('own output', 'ack', 'root applied'):
        values = [t[key] for t in taps if t[key] is not None]
        measure(f'seconds from tap to {key} (median, max)',
                (round(statistics.median(values), 3), max(values)) if values else None)
    applied = [v for t in taps for v in t['timeline event'].values() if v is not None]
    measure('seconds from tap to the timeline event on both panels (median, max)',
            (round(statistics.median(applied), 3), max(applied)) if applied else None)
    check('the root counted ten', shows(root, rings=10), shown(root))
    check('each panel heard ten', all_show(panels, heard=10)(), [shown(b) for b in panels])

    # A neighborhood field: left lights, then right lights and records what it hears.
    command(left, 'in light')
    wait(until=lambda: shows(left, lit=1), limit=5)
    began = time.monotonic()
    heard = False
    while time.monotonic() - began < 20 and not heard:
        wait(1)
        command(right, 'in light')
        wait(until=lambda: shown(right)['lit'] == 1, limit=3)
        heard = shows(right, near=1)
        if not heard:
            command(right, 'in light')  # off again, and retry once left's beacon has arrived
            wait(until=lambda: shown(right)['lit'] == 0, limit=3)
    check("right hears left's light", heard, shown(right))
    measure('seconds until a neighbour heard the light', round(time.monotonic() - began, 2))

    # 6. Airtime, idle and under input
    wait(5)
    idle, after = frames_per_second(30)
    measure('frames/s per board, idle', idle)
    check('idle within the budget', all(v['total'] <= 4 for v in idle.values()), idle)
    tapping = {'i': 0}

    def tap_both():
        for board in panels:
            command(board, 'in tap')
        tapping['i'] += 2

    busy, after = frames_per_second(20, tap_both)
    measure('taps during the busy minute', tapping['i'])
    measure('frames/s per board, tapping once a second on each panel', busy)
    check('busy within the budget', all(v['total'] <= 4.2 for v in busy.values()), busy)
    total = 10 + tapping['i']
    check('every busy tap is counted', wait(until=lambda: shows(root, rings=total), limit=30), shown(root))
    check('and applied on both panels', wait(until=all_show(panels, heard=total), limit=30), [shown(b) for b in panels])
    measure('longest loop in ms', {n: round(s['loop_us'] / 1000) for n, s in after.items()})
    measure('free heap after play', {n: s['heap'] for n, s in after.items()})
    measure('largest free block after play', {n: s['block'] for n, s in after.items()})
    measure('smallest free heap after play', {n: s['minheap'] for n, s in after.items()})
    measure('dropped for a full queue', {n: s['overflowed'] for n, s in after.items()})

    # 4. A panel restarts mid-run, after a clean restart and after a crash.
    for text in ('restart', 'crash'):
        restart_and_compare(right, text)
    check('the restarted panel still plays', command(right, 'in tap') == 1)
    total += 1
    check('and the root counts it once', wait(until=lambda: shows(root, rings=total), limit=15), shown(root))
    check('everyone hears of it', wait(until=all_show(panels, heard=total), limit=15), [shown(b) for b in panels])
    # Requests made while the root cannot hear are resent and applied once.
    command(left, 'isolate 1')
    for _ in range(3):
        command(left, 'in tap')
    wait(3)
    check('an isolated panel gets no acks', partial(left)['acked'] < partial(left)['made'], partial(left))
    began = time.monotonic()
    command(left, 'isolate 0')
    total += 3
    check('its requests are applied once it is back', wait(until=lambda: shows(root, rings=total), limit=60),
          shown(root))
    measure('seconds until held requests were applied', round(time.monotonic() - began, 2))
    check('and acked', wait(until=lambda: partial(left)['acked'] == partial(left)['made'], limit=30), partial(left))
    wait(5)
    check('none twice', shows(root, rings=total), shown(root))

    # 5. The root restarts: the game pauses, keeps its state, and resumes after a start.
    rings = shown(root)['rings']
    began = time.monotonic()
    root.output = None
    bench.restart(root)
    check('a root restart pauses the game', wait(until=all_show(panels, paused=True), limit=20),
          [shown(b) for b in panels])
    measure('seconds until both panels showed the pause', round(time.monotonic() - began, 2))
    check('the root keeps its count', wait(until=lambda: shows(root, rings=rings, paused=True), limit=10), shown(root))
    check('inputs are dropped while paused', command(left, 'in tap') == 0)
    command(root, 'start')
    check('a start resumes it', wait(until=all_show(panels, paused=False), limit=10))
    check('it plays on', command(left, 'in tap') == 1)
    total += 1
    check('counted once', wait(until=lambda: shows(root, rings=total), limit=15), shown(root))
    check('applied everywhere', wait(until=all_show(panels, heard=total), limit=15), [shown(b) for b in panels])

    # 7. A hard error and the failure log: the next run's setup gives right a class the console has no device adapter
    # for, so it cannot join. (A board that only declares such a class waits for another, docs/sessions.md.)
    command(right, 'isolate 1')
    second = bench.put(root, setup('bench', 2, 'partial-bench', [(right.mac, {}, 'sensor')]))
    command(root, f'create {second & 0xffff:x}')
    began = time.monotonic()
    command(right, 'isolate 0')
    check('right stops with Error::Setup', wait(until=lambda: right.error == 'Setup', limit=60), right.error)
    measure('seconds until right indicated the error', round(time.monotonic() - began, 2))
    errors = [status(right)['error'] for _ in range(3) if wait(1) or True]
    check('status keeps reporting it', errors == ['Setup'] * 3, errors)
    check('no output while it lasts', right.error == 'Setup')
    since = time.monotonic()
    bench.restart(right)
    wait(3)
    lastfail = [line for line in boot_lines(right, since) if line.startswith('TET LASTFAIL')]
    check('TET LASTFAIL Setup after a restart', len(lastfail) == 1 and lastfail[0].split()[2] == 'Setup', lastfail)
    check('the error comes back at once', wait(until=lambda: right.error == 'Setup', limit=30), right.error)
    start = len(right.lines)
    count = command(right, 'failures')
    listed = [line for line in right.lines[start:] if line.startswith('TET FAILURE ')]
    check('failures lists it once', count == 1 and len(listed) == 1, listed)
    latest = bench.put(root, setup('bench', 3, 'partial-bench', []))
    third = command(root, f'create {latest & 0xffff:x}')
    check('a new run clears it', wait(until=lambda: shown(right) is not None and right.error is None, limit=60),
          (right.error, right.output))
    check('a new run starts from nothing', wait(until=all_show(panels, taps=0, heard=0), limit=30),
          [shown(b) for b in panels])
    log(f'third session {third:x}')


error = None
try:
    run()
except BaseException as e:  # The results so far must be kept.
    error = e
    print('STOPPED', type(e).__name__, e, flush=True)
    log(f'STOPPED {type(e).__name__} {e}')
fails = {b.name: b.fails for b in boards}
log(f'FAILS {fails}')
(out / 'results.json').write_text(json.dumps({'results': results, 'measured': measured, 'fails': fails,
                                              'error': repr(error) if error else None}, indent=1))
failed = [r for r in results if not r[1]]
print(f'{len(results) - len(failed)} of {len(results)} checks passed;', 'firmware failures:', fails, flush=True)
sys.exit(1 if failed or error else 0)
