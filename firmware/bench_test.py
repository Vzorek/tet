#!/usr/bin/env python3
"""Plays a game on real boards: a root, two panels and a transceiver. Destroys what is on them.

With three boards the root, which has no part either, is the transceiver.

    benchd lease soc=esp32c3 --slot b:soc=esp32c3 --slot c:soc=esp32c3 --slot d:soc=esp32c3 --ttl 15m \\
        -- python bench_test.py <firmware build dir> <bench-panel package dir> <output dir> [--no-flash]
"""
import json
import pathlib
import statistics
import subprocess
import sys
import time

from bench import Bench, BoardError, leased_boards, make_log, setup

build, package_dir, out_dir = sys.argv[1:4]
flash = '--no-flash' not in sys.argv
out = pathlib.Path(out_dir)
out.mkdir(parents=True, exist_ok=True)
log = make_log(out / 'transcript.txt')
results, measured = [], {}
package = json.loads((pathlib.Path(package_dir) / 'package.json').read_text())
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
assert len(boards) in (3, 4), 'three or four boards are needed'
bench = Bench(boards, log)
root, left, right = boards[:3]
relay = boards[-1] if len(boards) == 4 else root
panels = [left, right]
wait, command, status = bench.wait, bench.command, bench.status


def shown(board):
    return json.loads(board.output) if board.output and board.output != 'null' else None


def shows(board, **values):
    output = shown(board)
    return output is not None and all(output[k] == v for k, v in values.items())


def both(**values):
    return lambda: all(shows(b, **values) for b in panels)


def timed(until, limit=20):
    began = time.monotonic()
    return round(time.monotonic() - began, 2) if wait(until=until, limit=limit) else None


def reach(board, *others):
    """Let a board hear only the given others. Boards outside this test are never heard."""
    command(board, 'hear ' + ' '.join(f'{other.mac:x}' for other in others or [board]))


def everyone_hears_everyone():
    for board in boards:
        reach(board, *(other for other in boards if other is not board))
        command(board, 'isolate 0')
        command(board, 'loss 0')


def restart(board, text='restart'):
    """Restart a board, which forgets whom it may hear."""
    bench.restart(board, text)
    reach(board, *(other for other in boards if other is not board))


def seen(board):
    return status(board)['seen']


def agree(count, limit=30):
    """Wait until every board knows that many events."""
    end = time.monotonic() + limit
    while time.monotonic() < end:
        if all(seen(b) == count for b in boards):
            return True
        wait(.3)
    return False


def new_session(setup_id, limit=60):
    """Create a session, and wait until all boards have taken their parts, paused."""
    command(root, f'create {setup_id:x}')
    session = status(root)['session']

    def ready():
        return all(s['session'] == session and (s['output'] != 'null' or s['relay'] == 1)
                   for s in map(status, boards))

    return timed(ready, limit)


def run():
    if flash:
        for board in boards:
            board.flash(build)
    for board in boards:
        board.open()
    wait(3)
    for board in boards:
        board.mac = int(status(board)['mac'], 16)
    # Each board hears nobody while the boards are wiped, or it would get the old game back from the others,
    # or from boards outside the test.
    for board in boards:
        reach(board)
    for board in boards:
        bench.restart(board, 'wipe')
    command(root, 'root 1')
    restart(root)
    everyone_hears_everyone()
    for board in boards[1:]:
        command(board, 'root 0')
    states = [status(b) for b in boards]
    check('blank boards', all(s['items'] == 0 and s['seq'] == 0 for s in states), states)
    check('one root', [s['root'] for s in states] == [1] + [0] * (len(boards) - 1))
    wait(5)
    measure('boards heard by the root', command(root, 'peers'))

    # Distribution
    game_id = bench.put(root, game)
    check('device computes the game id of the build', f'{game_id:016x}' == package['id'])
    entries = [(left.mac, 'panel', {'side': 'left'}), (right.mac, 'panel', {'side': 'right'})]
    first = bench.put(root, setup('bench', 1, 'bench-panel', entries))
    took = new_session(first)
    check('blank boards fetch game and setup, and take their parts', took is not None)
    measure('seconds until all boards had the game', took)
    check('the game is loaded paused', both(paused=True)())
    check('the transceiver has no part', status(relay)['problem'] == 'unassigned')
    check('inputs before the start are dropped', command(left, 'in tap') == 0)
    memory = [status(b) for b in panels]
    measure('free heap with a game', [s['heap'] for s in memory])
    measure('smallest free heap so far', [s['minheap'] for s in memory])
    measure('largest free block', [s['block'] for s in memory])

    # Start and play
    began = time.monotonic()
    command(root, 'start')
    check('the start reaches both panels', wait(until=both(paused=False), limit=10))
    measure('seconds for a start', round(time.monotonic() - began, 2))
    clocks = []
    for board in boards:
        before = time.monotonic()
        s = status(board)
        clocks.append((s['time'] - (before + time.monotonic()) / 2 * 1000, s['clock']))
    check('every board knows the time', all(c[1] for c in clocks))
    measure('clock spread in ms', round(max(c[0] for c in clocks) - min(c[0] for c in clocks)))
    check('clocks agree within a second', max(c[0] for c in clocks) - min(c[0] for c in clocks) < 1000)

    command(left, 'in tap')
    check('one side is not both', not wait(until=both(both=True), limit=1))
    command(right, 'in tap')
    check('both sides were touched', wait(until=both(both=True), limit=5))
    check('two taps are not three', both(three=False)())
    began = time.monotonic()
    command(left, 'in tap')
    check('three taps', wait(until=both(three=True), limit=5))
    measure('seconds for an event', round(time.monotonic() - began, 2))
    check('the transceiver stores events', agree(3))

    # Time
    began = time.monotonic()
    command(right, 'in light')
    check('fire', wait(until=both(fire=True), limit=5))
    moments = {}

    def hot():
        for board in panels:
            if board.name not in moments and shows(board, hot=True):
                moments[board.name] = time.monotonic() - began
        return len(moments) == 2

    check('both get hot', wait(until=hot, limit=15))
    measure('seconds until hot (10)', {k: round(v, 2) for k, v in moments.items()})
    check('after ten seconds', all(9 < v < 11.5 for v in moments.values()), moments)
    check('at the same moment', max(moments.values()) - min(moments.values()) < 1, moments)
    # Three taps and one more every two seconds make ten after fourteen seconds.
    check('full after fourteen seconds', wait(until=both(full=True), limit=8))
    full_after = time.monotonic() - began
    measure('seconds until full (14)', round(full_after, 2))
    check('not earlier or later', 13 < full_after < 16, full_after)
    check('ticks are not events', seen(left) == 4)

    # Restarts
    for text in ('restart', 'crash'):
        before = status(right)
        right.output = None
        restart(right, text)
        check(f'state survives a {text}', wait(until=lambda: shows(right, three=True, hot=True, full=True), limit=10),
              right.output)
        check(f'nothing is lost by a {text}', status(right)['records'] == before['records'])
        check(f'the clock comes back after a {text}', wait(until=lambda: status(right)['clock'] == 1, limit=8))
    check('the restarted panel still plays', command(right, 'in tap') == 1)
    check('and is heard', agree(5))

    # A restart of the root pauses the game.
    restart(root)
    check('a root restart pauses the game', wait(until=both(paused=True), limit=10))
    check('and keeps the events', seen(root) == 5, seen(root))
    check('inputs are dropped', command(left, 'in tap') == 0)
    command(root, 'start')
    check('an explicit start resumes it', wait(until=both(paused=False), limit=10))

    # A board out of reach during a pause: its events are discarded, as the manifest says by default.
    took = new_session(first)
    check('a new session is ready', took is not None)
    measure('seconds for a new session', took)
    check('it starts from nothing', both(both=False, three=False, fire=False)() and seen(left) == 0)
    command(root, 'start')
    check('it is started', wait(until=both(paused=False), limit=10))
    command(right, 'isolate 1')
    command(root, 'pause')
    check('left hears of the pause', wait(until=lambda: shows(left, paused=True), limit=10))
    wait(1.5)
    for _ in range(4):
        check('right plays on', command(right, 'in tap') == 1)
    check('and counts them', wait(until=lambda: shows(right, three=True), limit=3))
    began = time.monotonic()
    command(right, 'isolate 0')
    check('it learns of the pause', wait(until=lambda: shows(right, paused=True), limit=10))
    measure('seconds until a returning board knows', round(time.monotonic() - began, 2))
    check('what it did in the pause does not count', wait(until=both(three=False), limit=5))
    check('but is stored everywhere', agree(4))

    # A late board catches up, with the time.
    command(root, 'start')
    check('started again', wait(until=both(paused=False), limit=10))
    command(right, 'isolate 1')
    command(left, 'in light')
    check('left gets hot', wait(until=lambda: shows(left, hot=True), limit=15))
    check('right knows nothing', shows(right, fire=False, hot=False))
    began = time.monotonic()
    command(right, 'isolate 0')
    check('right catches up', wait(until=lambda: shows(right, fire=True, hot=True), limit=10))
    measure('seconds to catch up', round(time.monotonic() - began, 2))

    # Store and forward: left and right never hear each other, and the transceiver hears only one at a time.
    reach(left, relay)
    reach(right, relay)
    command(right, 'isolate 1')
    if relay is not root:
        reach(root)
    command(left, 'in tap')
    check('the transceiver gets it', wait(until=lambda: seen(relay) == 6, limit=15), seen(relay))
    check('right does not', seen(right) == 5, seen(right))
    command(left, 'isolate 1')
    began = time.monotonic()
    command(right, 'isolate 0')
    check('the transceiver passes it on', wait(until=lambda: seen(right) == 6, limit=20), seen(right))
    measure('seconds through the transceiver', round(time.monotonic() - began, 2))
    everyone_hears_everyone()
    check('everyone agrees again', agree(6))

    # A lost library is fetched from neighbours, without the root.
    command(root, 'isolate 1')
    right.output = None
    restart(right, 'wipelib')
    began = time.monotonic()
    check('a lost game comes back from neighbours', wait(until=lambda: shown(right) is not None, limit=30))
    measure('seconds to fetch the game from neighbours', round(time.monotonic() - began, 2))
    check('with all events', seen(right) == 6, seen(right))
    command(root, 'isolate 0')

    # A bad radio
    for board in boards:
        command(board, 'loss 1e')
    expected = seen(left)
    for i in range(20):
        expected += command(panels[i % 2], 'in tap')
        wait(.2)
    began = time.monotonic()
    check('30% packet loss', agree(expected, 60))
    measure('seconds to agree after losses', round(time.monotonic() - began, 2))
    everyone_hears_everyone()

    # Swapped parts, while everybody is around
    swapped = [(left.mac, 'panel', {'side': 'right'}), (relay.mac, 'panel', {'side': 'left'})]
    second = bench.put(root, setup('bench', 2, 'bench-panel', swapped))
    took = new_session(second)
    check('another lineup', took is not None)
    check('right became a transceiver', wait(until=lambda: status(right)['relay'] == 1, limit=20), status(right))
    check('the transceiver plays', wait(until=lambda: shown(relay) is not None, limit=20))
    command(root, 'start')
    wait(until=lambda: shows(relay, paused=False), limit=10)
    command(left, 'in tap')
    command(relay, 'in tap')
    check('the new lineup plays', wait(until=lambda: shows(left, both=True) and shows(relay, both=True), limit=10))
    check('old events are gone', agree(2))
    took = new_session(first)
    check('the first lineup returns', took is not None)
    command(root, 'start')
    check('and plays', wait(until=both(paused=False), limit=10))

    # A big game, fetched while another one runs
    big = pathlib.Path(package_dir).with_name('flood') / 'package.bin'
    if big.exists():
        entries_big = [(left.mac, 'badge', {'team': 'red'}), (right.mac, 'badge', {'team': 'blue'})]
        began = time.monotonic()
        big_id = bench.put(root, big.read_bytes())
        big_setup = bench.put(root, setup('big', 1, 'flood-watch', entries_big))
        command(root, f'create {big_setup:x}')
        arrived = wait(until=lambda: all(command(b, f'has {big_id:x}') for b in panels), limit=60)
        check('a 16 KB game arrives', arrived)
        measure('seconds for a 16 KB game, with upload', round(time.monotonic() - began, 2))
        wait(3)
        check('it is refused for lack of a device adapter',
              all(status(b)['problem'] == 'class badge has no device adapter for c3-console' for b in panels),
              [status(b)['problem'] for b in panels])
        measure('smallest free heap after it', [status(b)['minheap'] for b in boards])
        took = new_session(first)
        check('and the small game returns', took is not None)
        command(root, 'start')
        wait(until=both(paused=False), limit=10)

    # Quiet
    for _ in range(10):
        command(left, 'in tap')
        command(right, 'in tap')
    check('twenty events', agree(20))
    wait(10)
    before = {b.name: status(b) for b in boards}
    wait(60)
    after = {b.name: status(b) for b in boards}
    sent = sum(sum(after[n]['sent'].values()) - sum(before[n]['sent'].values()) for n in after)
    measure('packets per second of all agreeing boards', round(sent / 60, 1))
    check('a quiet network is quiet', sent / 60 < 15)
    measure('longest loop in ms', {n: round(after[n]['loop_us'] / 1000) for n in after})
    measure('heap lost in a minute', {n: before[n]['heap'] - after[n]['heap'] for n in after})
    check('no leak', all(before[n]['heap'] - after[n]['heap'] < 2000 for n in after))
    measure('smallest free heap', {n: after[n]['minheap'] for n in after})
    measure('free stack', {n: after[n]['stack'] for n in after})
    measure('dropped for a full queue', {n: after[n]['overflowed'] for n in after})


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
