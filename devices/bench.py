"""Drives boards running a devices firmware (semaphore, s3-root) over benchd lease paths. Meant to run under
`benchd lease ... -- python`; the device folders' bench scripts import it."""
import os
import pathlib
import re
import struct
import subprocess
import sys
import time

import serial


class BoardError(RuntimeError):
    pass


# The bench uses low radio power: its hub cannot power several boards at full power (devices/common/radio_power.hpp).
bench_build_power = 10  # CONFIG_ESP_PHY_MAX_WIFI_TX_POWER of a build with -DTET_BENCH=ON, devices/common/bench.defaults
bench_radio = 2  # dBm, what such a board says in `TET READY radio=`


def build_power(build):
    """The CONFIG_ESP_PHY_MAX_WIFI_TX_POWER that the firmware in build directory `build` was made with."""
    config = pathlib.Path(build, 'sdkconfig')
    found = re.search(r'^CONFIG_ESP_PHY_MAX_WIFI_TX_POWER=(\d+)', config.read_text() if config.exists() else '', re.M)
    if not found:
        raise BoardError(f'{build}: no sdkconfig with CONFIG_ESP_PHY_MAX_WIFI_TX_POWER; build it with -DTET_BENCH=ON')
    return int(found[1])


def check_bench_build(build):
    """Refuses a build for games: the bench flashes only builds made with -DTET_BENCH=ON."""
    power = build_power(build)
    if power > bench_build_power:
        raise BoardError(f'{build}: built for games, at {power} dBm; the bench needs a build with -DTET_BENCH=ON')


class Board:
    """One leased board. Reopens its port when the board resets and drops off USB."""

    def __init__(self, name, path, log):
        assert path.startswith('/run/benchd/'), 'only lease paths may be used'
        self.name, self.path, self.log = name, path, log
        self.port, self.buffer, self.lines = None, '', []
        self.output, self.mac, self.fails = None, None, []
        self.stamped = []  # (host monotonic seconds, line), to time what a board prints.
        self.error = None  # The hard error the board indicates (TET ERROR <Name>), until its next output.
        self.radio = None  # dBm, as the board said at boot.

    def flash(self, build, erase=False, reset='hard-reset', attempts=3, chip='esp32c3', flash_size='4MB',
              image='semaphore.bin', before='usb-reset'):
        """The defaults flash a semaphore (C3 over USB-Serial-JTAG); s3-root passes its own. Only a bench build."""
        check_bench_build(build)
        # A watchdog reset drops the board off USB, and not every host finds it again.
        command = [sys.executable, '-m', 'esptool', '--chip', chip, '--port', self.path, '--before', before,
                   '--after', reset, 'write-flash', '--flash-size', flash_size, *(['--erase-all'] if erase else []),
                   '0x0', f'{build}/bootloader/bootloader.bin',
                   '0x8000', f'{build}/partition_table/partition-table.bin',
                   '0x10000', f'{build}/{image}']
        for attempt in range(attempts):
            result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            self.log(f'{self.name}: flashing -> {result.returncode}')
            if result.returncode == 0:
                return
            self.log(result.stdout[-2000:])
            subprocess.run(['benchd', 'wait-ready'], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        raise BoardError(f'{self.name}: flashing failed')

    def open(self, timeout=40):
        end = time.monotonic() + timeout
        while True:
            try:
                self.close()
                self.port = serial.Serial(self.path, 115200, timeout=0)
                # Until now the host's terminal echoed what the board printed back to it: end that line.
                self.port.write(b'\n')
                return
            except (serial.SerialException, OSError) as error:
                if time.monotonic() > end:
                    raise BoardError(f'{self.name}: does not come back: {error}') from error
                subprocess.run(['benchd', 'wait-ready', '--settle', '1s'], stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL)
                time.sleep(.5)

    def close(self):
        if self.port:
            try:
                self.port.close()
            except OSError:
                pass
        self.port = None

    def pump(self):
        if not self.port:
            return
        try:
            data = self.port.read(8192)
        except (serial.SerialException, OSError):
            self.log(f'{self.name}: port lost, reopening')
            self.open()
            return
        self.buffer += data.decode(errors='replace')
        while '\n' in self.buffer:
            line, self.buffer = self.buffer.split('\n', 1)
            line = line.strip()
            if not line:
                continue
            self.log(f'{self.name}< {line}')
            # Boot output may end mid-line before a reply.
            if 'TET ' in line:
                line = line[line.index('TET '):]
            if line.startswith('TET OUTPUT '):
                self.output = line.split(' ', 3)[3]
                self.error = None
            # A hard error has a CamelCase name and no colon; a refused command is `TET ERROR <command>: <why>`.
            if line.startswith('TET ERROR ') and ':' not in line:
                self.error = line.split()[2]
            if line.startswith('TET READY '):
                self.mac = int(line.split()[2], 16)
                radio = re.search(r' radio=(\d+)', line)
                self.radio = int(radio[1]) if radio else None
                # A board at full power on the bench: built for games, or not by the bench's rules.
                if self.radio is None or self.radio > bench_radio:
                    self.fails.append(f'{line}: not at the bench\'s {bench_radio} dBm')
            if any(sign in line for sign in ('TET FAIL', 'Guru Meditation', 'abort()', 'assert failed', 'task_wdt')):
                self.fails.append(line)
            self.lines.append(line)
            self.stamped.append((time.monotonic(), line))

    def write(self, text):
        for attempt in range(3):
            try:
                self.port.write((text + '\n').encode())
                self.port.flush()
                return
            except (serial.SerialException, OSError):
                self.open()
        raise BoardError(f'{self.name}: cannot write')


class Bench:
    def __init__(self, boards, log):
        self.boards, self.log = boards, log

    def wait(self, seconds=None, until=None, limit=20):
        end = time.monotonic() + (seconds if seconds is not None else limit)
        while time.monotonic() < end:
            for board in self.boards:
                board.pump()
            if until and until():
                return True
            time.sleep(.005)
        return until is None

    def query(self, board, text, timeout=8):
        """Run a command: the words it answers with, and the lines printed since."""
        name = text.split()[0]
        start = len(board.lines)
        if not text.startswith('data'):
            self.log(f'{board.name}> {text}')
        board.write(text)
        found = []

        def answered():
            for line in board.lines[start:]:
                if line.startswith(f'TET OK {name} ') or line.startswith(f'TET ERROR {name}:'):
                    found.append(line)
            return bool(found)

        if not self.wait(until=answered, limit=timeout):
            board.write('status')  # A line broken by what the console still held when it was opened is lost.

        if not self.wait(until=answered, limit=timeout):
            raise BoardError(f'{board.name}: no answer to {text[:40]}')
        if found[0].startswith('TET ERROR'):
            raise BoardError(f'{board.name}: {found[0]}')
        return found[0].split()[3:], board.lines[start:]

    def command(self, board, text, timeout=8):
        """Run a command, returning the number it answers with."""
        return int(self.query(board, text, timeout)[0][0], 16)

    def status(self, board, timeout=8):
        start = len(board.lines)
        board.write('status')
        found = []

        def answered():
            found.extend(line for line in board.lines[start:] if line.startswith('TET STATUS '))
            return bool(found)

        if not self.wait(until=answered, limit=timeout):
            board.write('status')  # The first answer may follow on half a line that the console held when it was opened.

            if not self.wait(until=answered, limit=timeout):
                raise BoardError(f'{board.name}: no status')
        head, output = found[0].split(' output=', 1)
        values = dict(re.findall(r'(\w+)=("[^"]*"|\S+)', head))
        out = {k: int(v) if re.fullmatch(r'\d+', v) and k not in ('mac', 'session', 'setup', 'game') else v.strip('"')
               for k, v in values.items()}
        out['sent'] = {k: int(n) for k, n in re.findall(r'(\w+):(\d+)', values.get('sent', ''))}
        out['output'] = output
        return out

    def restart(self, board, text='restart', hear=None):
        """Restart a board and wait until it runs again. With `hear`, a list of MACs, the board hears only those from
        the moment it is ready: `hear` lasts until a restart, and a former root that hears another bench's root while
        it listens at boot stays an ordinary device (docs/devices.md#falling-back)."""
        start = len(board.lines)
        self.log(f'{board.name}> {text}')
        board.write(text)

        def ready():
            if not any(line.startswith('TET READY') for line in board.lines[start:]):
                return False

            if hear is not None:
                self.log(f'{board.name}> hear {" ".join(f"{mac:x}" for mac in hear)}')
                board.write('hear ' + ' '.join(f'{mac:x}' for mac in hear))

            return True

        # A wipe erases the whole journal, 11 MiB on an s3-root.
        if not self.wait(until=ready, limit=180 if text == 'wipe' else 30):
            # The greeting may be lost while USB comes back.
            board.open()
            if self.status(board)['uptime'] > 35000:
                raise BoardError(f'{board.name}: did not restart')

            if hear is not None:
                self.command(board, 'hear ' + ' '.join(f'{mac:x}' for mac in hear))

    def put(self, board, data):
        for i in range(0, len(data), 64):
            self.command(board, 'data ' + data[i:i + 64].hex())
        return self.command(board, 'put')


def string(text):
    raw = text.encode()
    return struct.pack('<H', len(raw)) + raw


format_version = 4  # tet::format_version (include/bricks/tet/format.hpp): a setup of another is refused


def setup(name, number, game, entries):
    """A setup with the number the organizer chose, as `tet::encode(const Setup&)`: rows of (mac, {key code: value},
    class), without the class for a board that declares its own."""
    out = b'S' + struct.pack('<HH', format_version, number) + string(name) + string(game) + struct.pack('<BBH', 0, 0, len(entries))
    for mac, values, *name in entries:
        row_class = name[0].encode() if name else b''
        out += struct.pack('<B', 1) + struct.pack('<Q', mac)[:6]
        out += struct.pack('<B', len(row_class)) + row_class + struct.pack('<B', len(values))
        for key, value in values.items():
            out += struct.pack('<II', key, value)
    return out


def leased_boards(log):
    paths = {k: v for k, v in sorted(os.environ.items()) if re.fullmatch(r'LAB_\w+_CONSOLE', k)}
    return [Board(name, path, log) for name, path in zip('ABCDE', paths.values())]


def make_log(filename):
    out, start = open(filename, 'w', buffering=1), time.monotonic()

    def log(text):
        out.write(f'{time.monotonic() - start:8.3f} {text}\n')

    return log
