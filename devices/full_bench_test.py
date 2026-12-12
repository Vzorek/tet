#!/usr/bin/env python3
"""Plays the full-bench game (ts/games/full-bench) on four boards: an s3-root as the full root and three semaphores
as two panels and a stall. Destroys what is on them.

    benchd lease soc=esp32s3 psram=octal --slot a:soc=esp32c3 --slot b:soc=esp32c3 --slot c:soc=esp32c3 --ttl 15m \\
        -- python full_bench_test.py <part> <output dir> <s3-root build dir> <semaphore build dir> <package dir>

Both builds are the bench's, with low radio power: `idf.py -C devices/<type> -B <build dir> -DTET_BENCH=ON build`; flashing
refuses any other (bench.py). The package dir is the output of `game-build-cli.js --project games/full-bench/tsconfig.json`. The parts go in this order,
each from what the last left on the boards, and each within one lease:

    flash           flashes all four (or those named after it: R A B C), erasing them, but for `keep`
    play            provisioning, linking by hand, play, shared values, conflicts, restarts, a device out of the root's reach
    life            ten minutes of rest: how long the root hears nothing of each device
    soak <minutes>  random play, restarts and absences; may be repeated (add `last` to end it: all must then agree)
"""
import json
import os
import pathlib
import random
import statistics
import sys
import threading
import time

from bench import Bench, Board, BoardError, make_log, setup

part, out_dir, root_build, device_build, package_dir = sys.argv[1:6]
out = pathlib.Path(out_dir)
out.mkdir(parents=True, exist_ok=True)
log = make_log(out / f'{part}.txt')
results, measured = [], {}
game = (pathlib.Path(package_dir) / 'package.bin').read_bytes()


def check(name, condition, detail=''):
    results.append((name, bool(condition), str(detail)))
    log(f'CHECK {name}: {condition} {detail}')
    print(('ok   ' if condition else 'FAIL '), name, detail if not condition else '', flush=True)
    return bool(condition)


def measure(name, value):
    measured[name] = value
    log(f'MEASURE {name}: {value}')
    print('     ', name, '=', value, flush=True)


root, a, b, c = boards = [Board(name, os.environ[f'LAB_{slot}_CONSOLE'], log)
                          for name, slot in (('R', 'DUT'), ('A', 'A'), ('B', 'B'), ('C', 'C'))]
devices = [a, b, c]
bench = Bench(boards, log)
wait, command, status, query = bench.wait, bench.command, bench.status, bench.query


def shown(board):
    return json.loads(board.output) if board.output and board.output != 'null' else None


def shows(board, **values):
    output = shown(board)
    return output is not None and all(output.get(k) == v for k, v in values.items())


def all_show(targets, **values):
    return lambda: all(shows(board, **values) for board in targets)


def first_shown(board, since, **values):
    """Seconds after `since` at which a board first printed an output with these values."""
    for stamp, line in board.stamped:
        if stamp >= since and line.startswith('TET OUTPUT ') and not line.endswith(' null'):
            output = json.loads(line.split(' ', 3)[3])
            if all(output.get(k) == v for k, v in values.items()):
                return round(stamp - since, 3)
    return None


def refused(board, text):
    """Why a board refuses a command; empty if it does not."""
    try:
        query(board, text)
        return ''
    except BoardError as error:
        return str(error)


def reach(board, *others):
    """Lets a board hear only these, or only itself."""
    command(board, 'hear ' + ' '.join(f'{other.mac:x}' for other in others or [board]))


def everyone_reaches_everyone():
    for board in boards:
        reach(board, *(other for other in boards if other is not board))


def cut(board):
    for other in boards:
        reach(other, *(one for one in boards if one not in (other, board)))
    reach(board)


def listed():
    """The root's `devices`, by MAC: {state, class, type, ...}."""
    found = {}
    while True:
        words, _ = query(root, f'devices {len(found):x}')
        if words[3] == '0':
            return found
        keys = ('state', 'class', 'type', 'heard')
        found[int(words[3], 16)] = dict(zip(keys, words[4:]), started=words[2])


def is_listed(board, **values):
    return all(listed().get(board.mac, {}).get(k) == v for k, v in values.items())


def poll_until(what, limit, every=.5):
    end = time.monotonic() + limit
    while True:
        if what():
            return True
        if time.monotonic() > end:
            return False
        wait(every)


def view(board):
    """The root's view of a device (`device`): records admitted, ms since heard, the values."""
    words, _ = query(root, 'device 0')
    for index in range(1, int(words[0], 16)):
        words, _ = query(root, f'device {index:x}')
        if len(words) > 2 and int(words[1], 16) == board.mac:
            return {'admitted': int(words[4], 16), 'heard': None if words[5] == '-' else int(words[5], 16),
                    'broken': words[6], 'values': [int(v, 16) for v in words[7].split(',')]}
    return None


# In the order of `Game::value`, which is that of the names.
PANEL = ('hit', 'hurt', 'coins', 'hits', 'left', 'met', 'refused', 'spins')


def viewed_right(board):
    seen, own = view(board), shown(board)
    return bool(seen) and all(seen['values'][PANEL.index(k)] == own[k] for k in PANEL if k in own)


def conflicts():
    """The root's conflicts: [(mac, time, words)]."""
    _, lines = query(root, 'conflicts')
    found = [line.split()[2:] for line in lines if line.startswith('TET CONFLICT ')]
    return [(int(words[0], 16), int(words[1]), words) for words in found]


def mode(panel, event):
    for _ in range(10):
        if shows(panel, at=event):
            return
        before = shown(panel)['at']
        command(panel, 'in light')
        wait(until=lambda: shown(panel)['at'] != before, limit=3)
    raise BoardError(f'{panel.name}: no mode {event}')


def tap(board):
    return command(board, 'in tap')


def memory(name):
    for board in boards:
        s = status(board)
        keys = ('heap', 'minheap', 'block', 'internal', 'mininternal', 'stack', 'node_us', 'tick_us', 'command_us',
                'loop_us', 'journal', 'sent', 'received', 'overflowed', 'uptime', 'error', 'warning')
        measure(f'memory {name} {board.name}', {k: s[k] for k in keys if k in s})


def start():
    command(root, 'start')
    return wait(until=all_show(boards, paused=False), limit=20)


def pause():
    command(root, 'pause')
    return wait(until=all_show(boards, paused=True), limit=20)


def hard_reset(board):
    """Resets a board by its reset line, as its button does: the firmware gets no word of it. Not a power cut."""
    board.port.dtr = False
    board.port.rts = True
    time.sleep(.2)
    board.port.rts = False


def open_all():
    for board in boards:
        board.open()
    wait(1)
    for board in boards:
        board.mac = int(bench.status(board, timeout=60)['mac'], 16)


# ---------------------------------------------------------------------------------------------------------------------

def run_flash():
    erase = 'keep' not in sys.argv[6:]

    def flash(board):
        if board is root:
            board.flash(root_build, erase=erase, chip='esp32s3', flash_size='16MB', image='s3-root.bin',
                        before='default-reset')
        else:
            board.flash(device_build, erase=erase)

    chosen = [board for board in boards if board.name in sys.argv[6:]] or boards
    threads = [threading.Thread(target=flash, args=(board,)) for board in chosen]
    for thread in threads:
        thread.start()
    for thread in threads:
        thread.join()
    open_all()
    wait(3)
    for board in boards:
        check(f'{board.name} boots', status(board)['error'] == 'none')


def provision():
    open_all()
    for board in boards:
        reach(board)
    for board in boards:
        bench.restart(board, 'wipe')
    command(root, 'root 1')
    command(root, 'class game')
    bench.restart(root)
    for board in devices:
        command(board, 'root 0')
        command(board, 'class')
        bench.restart(board)
    states = [status(board) for board in boards]
    check('blank boards, one root', [(s['items'], s['seq'], s['root']) for s in states] ==
          [(0, 0, 1), (0, 0, 0), (0, 0, 0), (0, 0, 0)], states)
    memory('blank')

    everyone_reaches_everyone()
    wait(3)
    bench.put(root, game)
    plan = 1
    bench.put(root, setup('bench', plan, 'full-bench', []))
    measure('package bytes', len(game))
    began = time.monotonic()
    command(root, f'create {plan:x}')
    check('the root shows its part', wait(until=lambda: shows(root, paused=True), limit=20), root.output)
    measure('seconds from create to the root showing its part', round(time.monotonic() - began, 2))
    check('three devices without a class wait for one',
          poll_until(lambda: all(is_listed(board, state='waiting') for board in devices), 90, 1), listed())
    measure('seconds from create to all three waiting', round(time.monotonic() - began, 2))


def linking():
    words, _ = query(root, 'classes semaphore')
    check('a semaphore may be a panel or a stall', words == ['semaphore', 'panel,stall'], words)
    command(root, f'blink {a.mac:012x}')
    check('a board blinks', wait(until=lambda: 'TET BLINK' in a.lines, limit=10))
    wait(5)
    check('and only that one', not any('TET BLINK' in board.lines for board in (root, b, c)))
    check('no link to the root\'s class', 'cannot be linked' in refused(root, f'link game {a.mac:012x}'))
    check('no link of an unknown device', 'is not known' in refused(root, 'link panel 0123456789ab'))

    began = time.monotonic()
    check('linking waiting devices keeps the session',
          command(root, f'link panel {a.mac:012x} {b.mac:012x}') == 2 and command(root, f'link stall {c.mac:012x}') == 1)
    check('they join, each with its class',
          poll_until(lambda: is_listed(a, state='joined') and is_listed(b, state='joined') and
                     is_listed(c, state='joined', **{'class': 'stall'}), 90, 1), listed())
    check('and show their parts', wait(until=all_show(devices, paused=True), limit=60), [x.output for x in devices])
    measure('seconds from the link to all three showing their part', round(time.monotonic() - began, 2))
    memory('loaded')

    # Relinking before the start: the device starts its new class over in the same session.
    query(root, 'param hit 60')
    began = time.monotonic()
    check('relinking one that has joined keeps the session', command(root, f'link stall {b.mac:012x}') == 1)
    check('it plays the new class', wait(until=lambda: shown(b) is not None and 'spins' not in shown(b), limit=90), b.output)
    check('all take part again', wait(until=all_show(boards, paused=True), limit=90), [x.output for x in boards])
    measure('seconds from relinking to all showing their part', round(time.monotonic() - began, 2))
    words, _ = query(root, 'params 0')
    check('the param outlives it', words == ['2', 'hit', '60', '1', '1000'], words)
    check('back to a panel', command(root, f'link panel {b.mac:012x}') == 1 and
          wait(until=lambda: shown(b) is not None and 'spins' in shown(b), limit=90), b.output)
    check('unlinking makes it wait', command(root, f'unlink {a.mac:012x}') == 1 and
          wait(until=lambda: a.output == 'null', limit=60) and
          poll_until(lambda: is_listed(a, state='waiting'), 90, 1), (a.output, listed()))
    command(root, f'link panel {a.mac:012x}')
    check('linked again, it joins', wait(until=all_show(boards, paused=True), limit=90), [x.output for x in boards])
    poll_until(lambda: all(is_listed(board, state='joined') for board in devices), 30, 1)


def playing():
    began = time.monotonic()
    command(root, 'start')
    check('the start reaches all', wait(until=all_show(boards, paused=False), limit=20))
    measure('seconds from the start to each', {x.name: first_shown(x, began, paused=False) for x in boards})
    check('no relink after the start', 'the game has started' in refused(root, f'link panel {c.mac:012x}'))
    check('a pause reaches all', pause())
    check('no relink in a pause either', 'the game has started' in refused(root, f'link panel {c.mac:012x}'))
    check('a tap in a pause does nothing', tap(a) == 0)
    check('a start goes on', start())

    # Shared values by gossip, and a param changed in play.
    query(root, 'param hit 10')
    wait(3)
    hp = shown(root)['hp']
    delays, admitted = [], []
    status(root)
    for i in range(30):
        board = devices[i % 3]
        if board is not c:
            mode(board, 'hit')
        hp -= 10
        since = time.monotonic()
        check_made = tap(board)
        wait(until=all_show(boards, hp=hp), limit=10)
        delays.append({x.name: first_shown(x, since, hp=hp) for x in boards if x is not board})
        admitted.append(status(root)['node_us'])
        wait(.3)
    check('30 hits of 10 each show everywhere', all_show(boards, hp=hp)(), [x.output for x in boards])
    by_device = [v for d in delays for k, v in d.items() if k != 'R' and v is not None]
    by_root = [d['R'] for d in delays if d['R'] is not None]
    slow = [x for d in delays for x in d.values() if x is None]
    check('each within 10 s', not slow, delays)
    measure('seconds from a tap to another device showing it (median, max)', (statistics.median(by_device), max(by_device)))
    measure('seconds from a tap to the root showing it (median, max)', (statistics.median(by_root), max(by_root)))
    measure('us of the root\'s longest pass for each hit (median, max)', (statistics.median(admitted), max(admitted)))
    tap(a)
    hp -= 10
    measure('us of one event on a C3, hit (command)', status(a)['command_us'])

    since = time.monotonic()
    query(root, 'share set 0 800 add 1 5')
    check('share set and add show everywhere', wait(until=all_show(boards, hp=800, pot=5), limit=15),
          [x.output for x in boards])
    measure('seconds from share set to each', {x.name: first_shown(x, since, hp=800) for x in boards})
    _, lines = query(root, 'share')
    check('share lists them', [x for x in lines if x.startswith('TET SHARED')] == ['TET SHARED 0 800', 'TET SHARED 1 5'], lines)
    check('a repeat is refused', 'another change since' in refused(root, 'share after 0 add 1 5'))

    mode(a, 'spin')
    for _ in range(5):
        tap(a)
    check('a callback changes own and shared state', wait(until=lambda: shows(a, spins=5), limit=5) and
          wait(until=all_show(boards, pot=10), limit=15), [x.output for x in boards])
    measure('us of one event on a C3, a callback (command)', status(a)['command_us'])

    mode(a, 'pay')
    coins = shown(a)['coins'], shown(c)['coins']
    took = []
    for i in range(1, 6):
        since = time.monotonic()
        tap(a)
        wait(until=lambda: shows(a, coins=coins[0] - i) and shows(c, coins=coins[1] + i), limit=25)
        took.append((first_shown(c, since, coins=coins[1] + i), first_shown(a, since, coins=coins[0] - i)))
        wait(.5)
    check('five transactions settle', shows(a, coins=coins[0] - 5) and shows(c, coins=coins[1] + 5), (a.output, c.output))
    measure('seconds of a transaction (stall, panel)', took)
    check('the encounters ran', shown(a)['met'] >= 1 and shown(b)['met'] >= 1, (a.output, b.output))
    since = time.monotonic()
    check('the root\'s view of a panel is right', poll_until(lambda: viewed_right(a), 120, 1), (view(a), a.output))
    measure('seconds until the root\'s view was right', round(time.monotonic() - since, 1))
    memory('in play')


def conflict():
    check('no conflicts yet', conflicts() == [])
    measure('us of conflicts, empty', status(root)['command_us'])
    query(root, 'share set 0 400')
    wait(until=all_show(boards, hp=400), limit=15)
    mode(b, 'nurse')
    cut(b)
    query(root, 'share set 0 900')
    check('a device out of touch does not hear', not wait(until=lambda: shows(b, hp=900), limit=6), b.output)
    tap(b)
    mode(b, 'mend')
    tap(b)
    check('it plays on alone', wait(until=lambda: shows(b, hp=420), limit=5), b.output)
    wait(until=lambda: shows(b, left=1), limit=30)
    check('and the stall has left it', shows(b, left=1), b.output)
    everyone_reaches_everyone()
    since = time.monotonic()
    check('back in touch, all agree', wait(until=all_show(boards, hp=920), limit=30), [x.output for x in boards])
    measure('seconds from its return to all agreeing', round(time.monotonic() - since, 2))
    check('the root lists two conflicts', poll_until(lambda: len(conflicts()) == 2, 120, 2), conflicts())
    measure('seconds from its return to both conflicts', round(time.monotonic() - since, 1))
    measure('conflicts', [' '.join(words) for _, _, words in conflicts()])
    measure('us of conflicts, two again', status(root)['command_us'])
    high = [x for x in conflicts() if x[2][8] == 'high']
    if not check('one for the organizer, from that device', len(high) == 1 and high[0][0] == b.mac, high):
        return
    log(f'warning {status(root)["warning"]}')
    check('the root warns', status(root)['warning'] != '')
    at = f'{b.mac:012x} {high[0][1]}'
    query(root, f'conflicts apply {at}')
    check('applied: its merge takes its place everywhere', wait(until=all_show(boards, hp=911), limit=15),
          [x.output for x in boards])
    query(root, f'conflicts dismiss {at}')
    check('taken back', wait(until=all_show(boards, hp=920), limit=15), [x.output for x in boards])
    # It is settled two minutes after it happened, a pause or not (`RootPlay::settle_ms`).
    pause()
    check('the automatic one applies by itself', wait(until=all_show(boards, hp=910), limit=130), [x.output for x in boards])
    measure('conflicts in the end', [' '.join(words) for _, _, words in conflicts()])
    start()


def restarts():
    for board, text in ((a, 'restart'), (a, 'crash'), (c, 'reset')):
        wait(3)
        before = {k: v for k, v in shown(board).items() if k != 'at'}
        # A restarted device's screen shows what it saved of the others, then what they tell it.
        since = time.monotonic()
        board.output = None
        if text == 'reset':
            hard_reset(board)
        else:
            bench.restart(board, text)
        back = wait(until=lambda: shown(board) is not None, limit=40)
        took = round(time.monotonic() - since, 2)
        check(f'{board.name} comes back after a {text}', back, board.output)
        measure(f'seconds until {board.name} shows its part after a {text}', took)

        def same():
            now = shown(board)
            return now is not None and all(now[k] == v for k, v in before.items() if k not in ('met', 'left'))

        check(f'with its state as it was', wait(until=same, limit=20), (before, board.output))
        measure(f'and as it was', round(time.monotonic() - since, 2))
        check(f'{board.name} plays on', tap(board) == 1 or 'at' in shown(board))

    for text in ('restart', 'crash', 'reset'):
        wait(2)
        before = shown(root)
        since = time.monotonic()
        root.output = None
        if text == 'reset':
            hard_reset(root)
        else:
            bench.restart(root, text)
        check(f'the root comes back after a {text}', wait(until=lambda: shown(root) is not None, limit=60), root.output)
        measure(f'seconds until the root shows its part after a {text}', round(time.monotonic() - since, 2))
        check('the game is paused everywhere', wait(until=all_show(boards, paused=True), limit=30), [x.output for x in boards])
        check('with the values as they were', wait(until=all_show(boards, hp=before['hp'], pot=before['pot']), limit=30),
              (before, [x.output for x in boards]))
        check('a start goes on', start())
    # A device that restarts during a pause, which the root ends meanwhile.
    pause()
    bench.restart(b)
    check('a device restarted in a pause comes back paused', wait(until=lambda: shows(b, paused=True), limit=30), b.output)
    check('and starts with the others', start())


def relayed():
    """A hears only B, and is heard by B alone."""
    reach(a, b)
    reach(root, b, c)
    reach(c, root, b)
    wait(3)
    query(root, 'share set 0 500')
    check('a relayed device hears the root', wait(until=all_show(boards, hp=500), limit=20), a.output)
    mode(a, 'hit')
    delays = []
    for i in range(10):
        since = time.monotonic()
        tap(a)
        wait(until=all_show([root], hp=490 - 10 * i), limit=20)
        delays.append(first_shown(root, since, hp=490 - 10 * i))
        wait(.5)
    check('ten relayed hits count', all(d is not None for d in delays), delays)
    if None not in delays:
        measure('seconds from a relayed device\'s tap to the root (median, max)', (statistics.median(delays), max(delays)))
    check('its records reach the root', poll_until(lambda: viewed_right(a), 180, 2), (view(a), a.output))
    check('a pause and a start reach it', pause() and start())


def run_play():
    provision()
    linking()
    playing()
    conflict()
    restarts()
    relayed()
    memory('after play')


def run_life():
    open_all()
    worst, since = {}, time.monotonic()
    while time.monotonic() - since < 600:
        wait(10)
        for board in devices:
            worst.setdefault(board.name, []).append(view(board)['heard'])
    log(f'{worst}')
    measure('longest silence of each device in ten minutes, s',
            {k: round(max(x for x in v if x is not None) / 1000) for k, v in worst.items()})
    check('none is silent over five minutes', all(x is not None and x < 300_000 for v in worst.values() for x in v), worst)


def run_soak():
    minutes = float(sys.argv[6])
    last = 'last' in sys.argv[7:]
    open_all()
    everyone_reaches_everyone()
    pick = random.Random(time.time())
    expected = {board.name: 0 for board in boards}
    events, problems = {}, []
    until = time.monotonic() + minutes * 60
    start_lines = {board.name: len(board.lines) for board in boards}
    if not all_show(boards, paused=False)():
        start()
    away, back_at = None, 0
    next_report = next_pause = next_restart = next_away = 0
    now = time.monotonic()
    next_pause, next_restart, next_away = now + 200, now + 100, now + 50

    def count(what):
        events[what] = events.get(what, 0) + 1

    while time.monotonic() < until:
        now = time.monotonic()
        board = pick.choice(devices)
        try:
            if board is not c and shown(board) and pick.random() < .3:
                mode(board, pick.choice(('hit', 'nurse', 'mend', 'spin', 'pay')))
            if tap(board):
                count('events')
            if (shown(root) or {}).get('hp', 1) < 200 and pick.random() < .3:
                query(root, f'share add 0 {pick.randint(100, 600)}')
                count('organizer changes')
            if away and now > back_at:
                everyone_reaches_everyone()
                away, next_away = None, now + pick.uniform(60, 120)
            elif not away and now > next_away:
                away = pick.choice(devices)
                cut(away)
                back_at = now + pick.uniform(30, 90)
                count('absences')
            if now > next_restart:
                who = pick.choice(boards)
                how = pick.choice(('restart', 'crash', 'reset'))
                log(f'SOAK {how} {who.name}')
                expected[who.name] += 1
                who.output, since = None, time.monotonic()
                if how == 'reset':
                    hard_reset(who)
                else:
                    bench.restart(who, how)
                count('restarts')
                next_restart = now + pick.uniform(90, 200)
                wait(until=lambda: shown(who) is not None, limit=60)
                log(f'SOAK {who.name} back after {time.monotonic() - since:.2f} s')
                if who is root:
                    measure('seconds until the root shows its part, its journal', (round(time.monotonic() - since, 2),
                                                                                   status(root)['journal']))
                    command(root, 'start')
            if now > next_pause:
                pause_at = time.monotonic()
                command(root, 'pause')
                wait(pick.uniform(5, 15))
                query(root, f'param hit {pick.randint(5, 50)}')
                command(root, 'start')
                count('pauses')
                next_pause = now + pick.uniform(150, 300)
            if now > next_report:
                next_report = now + 60
                memory(f'soak {round((now - until) / 60 + minutes)} min')
                found = conflicts()
                measure('conflicts listed, us', (len(found), status(root)['command_us']))
                undecided = [x for x in found if x[2][10] == 'open' and x[2][8] != 'auto']
                for mac, when, words in undecided[:2]:
                    verb = pick.choice(('apply', 'dismiss')) if words[9] == 'merge' else 'dismiss'
                    try:
                        query(root, f'conflicts {verb} {mac:012x} {when}')
                        count(f'conflicts {verb}')
                    except BoardError as error:
                        problems.append(str(error))
        except BoardError as error:
            problems.append(str(error))
            log(f'PROBLEM {error}')
        wait(pick.uniform(.5, 2))

    everyone_reaches_everyone()
    measure('events and all', events)
    measure('refused or unanswered commands', problems)
    ready = {board.name: sum(line.startswith('TET READY') for line in board.lines[start_lines[board.name]:]) for board in boards}
    measure('boots seen, of those made', (ready, expected))
    check('no boot that was not made', all(ready[k] <= expected[k] for k in ready), (ready, expected))
    errors = {board.name: [line for line in board.lines if line.startswith('TET ERROR ') and ':' not in line or
                           line.startswith('TET FAIL')] for board in boards}
    check('no hard error', not any(errors.values()), errors)
    held_up = {board.name: [x for x in board.fails if 'task_wdt: Task watchdog' in x] for board in boards}
    check('no loop pass of 5 s', not any(held_up.values()), held_up)
    if not last:
        return
    command(root, 'pause')
    check('a pause reaches all', wait(until=all_show(boards, paused=True), limit=60), [x.output for x in boards])

    def agree():
        values = {(o['hp'], o['pot']) if (o := shown(x)) else None for x in boards}
        return len(values) == 1 and None not in values

    wait(10)
    check('all show the same shared values', wait(until=agree, limit=120), [x.output for x in boards])
    check('the root\'s view of each panel is right', poll_until(lambda: viewed_right(a) and viewed_right(b), 300, 3),
          [(view(x), x.output) for x in (a, b)])
    check('the root\'s view of the stall is right', poll_until(lambda: view(c)['values'][2:4] ==
          [shown(c)['coins'], shown(c)['hits']], 300, 3), (view(c), c.output))
    measure('coins, 2,000 at the start', {x.name: shown(x)['coins'] for x in devices})
    measure('failures recorded', {x.name: command(x, 'failures') for x in boards})
    memory('after the soak')


error = None
try:
    {'flash': run_flash, 'play': run_play, 'life': run_life, 'soak': run_soak}[part]()
except BaseException as e:  # The results so far must be kept.
    error = e
    print('STOPPED', type(e).__name__, e, flush=True)
    log(f'STOPPED {type(e).__name__} {e}')
fails = {board.name: board.fails for board in boards}
log(f'FAILS {fails}')
(out / f'{part}.json').write_text(json.dumps({'results': results, 'measured': measured, 'fails': fails,
                                              'error': repr(error) if error else None}, indent=1))
failed = [r for r in results if not r[1]]
print(f'{len(results) - len(failed)} of {len(results)} checks passed;', 'firmware failures:', fails, flush=True)
sys.exit(1 if failed or error else 0)
