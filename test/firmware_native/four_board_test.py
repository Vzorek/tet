"""Play the generated native resource game on four Benchd-leased ESP32-C3 boards."""

import argparse
from contextlib import ExitStack
import json
from pathlib import Path
import subprocess
import time

import serial
from bench_test import Console, BenchError, require, matching, candidate, advance_commit, lease_for

class GameConsole(Console):
    def open(self):
        self.close()
        # These USB-JTAG consoles reset when DTR/RTS are both deasserted.
        # Keep the normal serial-open line state while driving the game.
        self.port = serial.Serial(self.path, 115200, timeout=.05, write_timeout=2)
        self.buffer = b""

    def status(self):
        # Read-only polling can safely recover a lost serial reply; never retry
        # a gameplay command whose durable acceptance is ambiguous.
        for attempt in range(3):
            try:
                return super().status()
            except BenchError as error:
                if "no reply to 'status'" not in str(error) or attempt == 2:
                    raise
                self.log(f"retry status after missing reply; partial={self.buffer!r}")
                self.buffer = b""


DURABLE = ('role', 'committed', 'purchases', 'rejected', 'resources', 'committed_rejected',
           'factory', 'visits', 'image', *(f'recv{i}' for i in range(4)), *(f'seal{i}' for i in range(4)))


def play(boards, report, timeout, idle_seconds):
    def observe(label, announce=True):
        states = [board.status() for board in boards]
        for state in states:
            require(all(key in state for key in DURABLE), 'firmware must expose all four origins')
        report['observations'].append({'stage': label, 'boards': states})
        if announce:
            print(label + ': ' + str([{k: s[k] for k in ('role', 'committed', 'purchases', 'rejected', 'visits', 'factory')}
                                     for s in states]), flush=True)
        return states

    def await_all(label, expected):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            states = observe(label, False)
            if all(matching(state, expected) for state in states):
                print(label + ': all four boards agree', flush=True)
                return states
            time.sleep(.25)
        raise BenchError(f'{label}: expected {expected}; received {states}')

    initial = observe('initial firmware')
    macs = [state['mac'] for state in initial]
    require(len(set(macs)) == 4, 'four distinct physical boards required')
    report['macs'] = macs
    for state in initial:
        require(state.get('radio_on') == 0 and state['online'] == 0, 'firmware must boot with radio stopped')
        require(state.get('cpu_mhz') == 160 and state.get('tx_power_qdbm') == 8,
                'power-limited fixture must run at 160 MHz and read back 2 dBm TX power')
    report['power_profile'] = {'cpu_mhz': 160, 'tx_power_qdbm': 8, 'boot_radio_on': False,
                               'radio_start_stagger_seconds': .5, 'modem_sleep': False}
    for board in boards:
        board.command('down')
    for board in boards:
        blank = board.reset('wipe')
        require(blank['role'] == -1 and blank['committed'] == 0, 'test wipe must clear game state')
        board.command('down')
    for origin, board in enumerate(boards):
        board.command(f'setup {origin} ' + ' '.join(macs))
    await_all('four players partitioned', {'online': 0, 'purchases': 0, 'resources': 1, 'committed': 0})

    # Every player buys the one shared resource while disconnected. All can
    # visit camp and permanently unlock the factory independently of that race.
    boards[0].command('seal 20')
    proposals = []
    for origin, board in enumerate(boards):
        proposals.append(candidate(board, 'spend', origin, 1))
        if origin == 0:
            accepted, early = board.request('commit')
            require(not accepted and early.get('result') == 'waiting', 'timeout must not commit immediately')
        candidate(board, 'visit', origin, 2)
        board.command('checkpoint')
        candidate(board, 'unlock', origin, 3)
    require(all(p['timestamp'] < proposals[0]['timestamp'] for p in proposals[1:]), 'remote spends must be strictly late')
    await_all('local gameplay and stable unlocks', {'purchases': 1, 'rejected': 0, 'factory': 1, 'visits': 1, 'committed': 0})
    for board in boards[1:]:
        accepted, rejected = board.request('commit')
        require(not accepted and rejected.get('result') == 'not_authority', 'only root may commit')
    report['commits'].append(advance_commit(boards[0], 0, 0, 1))
    isolated = observe('root commits during partition')
    for origin, state in enumerate(isolated):
        require(all(state[f'recv{i}'] == (3 if i == origin else 0) for i in range(4)), 'partition leaked a remote operation')

    # Recover a player's checkpoint plus unlock suffix before reconnection.
    before = boards[3].status()
    after = boards[3].reset('reboot')
    require(all(before[key] == after[key] for key in DURABLE), 'checkpoint/suffix recovery changed player state')
    for board in boards:
        board.command('up')
        time.sleep(.5)  # Stagger radio startup on the shared, power-limited USB hub.
    expected = {'online': 1, 'purchases': 1, 'rejected': 3, 'resources': 0, 'factory': 1, 'visits': 4,
                'committed': 1, **{f'recv{i}': 3 for i in range(4)}}
    states = await_all('three conflicting purchases reconciled', expected)
    require(all(s['sent'] > 0 and s['received'] > 0 for s in states), 'each board must exchange real radio traffic')

    # Fresh Flood sequence exercises application deduplication.
    time.sleep(2)
    before_duplicates = sum(board.status()['duplicates'] for board in boards)
    boards[0].command('duplicate 1')
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        states = observe('duplicate retry', False)
        if sum(s['duplicates'] for s in states) > before_duplicates:
            break
        time.sleep(.25)
    else:
        raise BenchError('duplicate did not reach another board')
    await_all('duplicate leaves game unchanged', expected)
    for position in range(1, 12):
        report['commits'].append(advance_commit(boards[0], position))
    expected.update(committed=12, committed_rejected=3)
    await_all('twelve committed game actions', expected)
    for board in boards:
        board.command('seal 1000')
    expected.update({f'seal{i}': 1000 for i in range(4)})
    await_all('all four origin seals propagated', expected)

    # Fill the bounded game history with one more visit from every player.
    for origin, board in enumerate(boards):
        candidate(board, 'visit', origin, 4)
    expected.update(visits=8, **{f'recv{i}': 4 for i in range(4)})
    await_all('sixteen game actions retained', expected)
    for board in boards:
        before = board.status()
        accepted, refused = board.request('visit')
        require(not accepted and refused.get('result') == 'full', 'full history must reject another action')
        after = board.status()
        require(all(before[key] == after[key] for key in DURABLE), 'capacity refusal changed state or durable history')
    for position in range(12, 16):
        report['commits'].append(advance_commit(boards[0], position))
    expected.update(committed=16)
    await_all('all sixteen actions committed', expected)

    # Isolate all peers so flash recovery is measured without radio repair.
    for board in boards:
        board.command('down')
        board.command('checkpoint')
    for board in boards:
        before = board.status()
        after = board.reset('reboot')
        require(after.get('radio_on') == 0 and after['online'] == 0, 'reboot must keep radio stopped')
        require(after['mac'] == before['mac'] and after['uptime'] < before['uptime'], 'board must actually reboot')
        require(all(before[key] == after[key] for key in DURABLE), 'full game recovery changed durable state')
        board.command('down')
    for board in boards:
        board.command('up')
        time.sleep(.5)  # Stagger radio startup on the shared, power-limited USB hub.
    await_all('all four boards recover the game after reboot', expected)
    baseline = observe('idle baseline')
    start = time.monotonic()
    while (remaining := idle_seconds - (time.monotonic() - start)) > 0:
        time.sleep(min(2, remaining))
        states = observe('idle sample', False)
        require(all(matching(s, expected) for s in states), 'idle game state regressed')
    final = observe('idle final')
    report['idle_seconds'] = time.monotonic() - start
    report['idle_packets_per_second'] = sum(b['sent'] - a['sent'] for a, b in zip(baseline, final)) / report['idle_seconds']
    report['idle_heap_loss'] = [a['heap_free'] - b['heap_free'] for a, b in zip(baseline, final)]
    require(all(loss < 2000 for loss in report['idle_heap_loss']), 'idle heap growth exceeds tolerance')
    measurements = [s for event in report['observations'] for s in event['boards']]
    for key in ('radio_peak', 'runtime_peak', 'runtime_wifi_peak'):
        report[key] = max(s[key] for s in measurements)
    require(0 < report['radio_peak'] <= 192, 'packet budget exceeded')
    require(0 < report['runtime_wifi_peak'] <= 60 * 1024, 'incremental runtime + Wi-Fi budget exceeded')
    report['final_states'] = final


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--boards', nargs=4, required=True, metavar='LEASED_CONSOLE')
    parser.add_argument('--log-dir', type=Path, required=True)
    parser.add_argument('--timeout', type=float, default=75)
    parser.add_argument('--idle-seconds', type=float, default=60)
    parser.add_argument('--survival', action='store_true', help='run the on-device survival benchmark after radio testing')
    args = parser.parse_args()
    if not 0 < args.idle_seconds < float('inf'):
        parser.error('--idle-seconds must be positive and finite')
    lease = lease_for(args.boards, None)
    args.log_dir.mkdir(parents=True, exist_ok=True)
    report = {'ok': False, 'lease': lease, 'observations': [], 'commits': []}
    try:
        with ExitStack() as cleanup:
            boards = []
            for i, path in enumerate(args.boards):
                log = cleanup.enter_context((args.log_dir / f'board{i}.log').open('w'))
                board = GameConsole(path, lease, log, f'board{i}')
                cleanup.callback(board.close)
                board.open()
                boards.append(board)
            try:
                play(boards, report, args.timeout, args.idle_seconds)
            finally:
                for board in boards:
                    try:
                        board.command('down')
                    except (BenchError, serial.SerialException, OSError) as error:
                        board.log(f'could not stop radio traffic: {error}')
            if args.survival:
                report['survival'] = [board.command('survival') for board in boards]
            report['ok'] = True
    except (BenchError, serial.SerialException, OSError, subprocess.SubprocessError) as error:
        report['error'] = str(error)
        print(f'FAIL: {error}', flush=True)
    finally:
        (args.log_dir / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
    print({k: v for k, v in report.items() if k not in ('observations', 'commits', 'final_states')}, flush=True)
    return 0 if report['ok'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
