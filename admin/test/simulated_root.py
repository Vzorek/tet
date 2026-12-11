"""A simulated root on a pseudo-terminal, answering the console as the firmware does: for root_service.py and try_page.py."""
import hashlib
import os
import pty
import select
import struct
import threading
import time

class Root:
    def __init__(self):
        self.fd, self.slave = pty.openpty()
        self.stop = False
        self.commands = []
        self.staging = b''
        self.objects = {}
        self.version = 0
        self.nonce = 0
        self.session = 0
        self.seq = 0
        self.run = 0
        self.running = 0
        self.fail = None
        self.reject = None
        self.wrong_hash = False
        self.wrong_state = False
        self.oversized_log = False
        self.corrupt_read = False
        self.hard_error = None
        self.hard_error_sent = False
        self.reject_reason = 'missing game package'
        self.late = []  # Lines that come only when the admin's next `syncN` arrives, before it is answered.
        self.lose_syncs = 0
        self.silent = False  # Unplugged: nothing is read or answered.
        self.unplug_at = None  # Unplugs when this command arrives, after doing it (a lost answer) if it is `create`.
        self.devices = []  # A full root's views: dicts of id, class, kind, heard (ms or None) or at (time.monotonic), broken, values.
        self.fields = {}  # Per class, its `fields` list.
        self.encounters = []  # (device, neighbor, kind)
        self.thread = threading.Thread(target=self.loop)
        self.thread.start()

    def loop(self):
        pending = b''
        while not self.stop:
            try:
                if not select.select([self.fd], [], [], .05)[0]:
                    continue
                pending += os.read(self.fd, 4096)
            except (OSError, ValueError):  # Unplugged.
                time.sleep(.02)
                continue
            if self.silent:
                pending = b''
                continue
            while b'\n' in pending and not self.silent:
                line, pending = pending.split(b'\n', 1)
                line = line.decode().strip()
                self.commands.append(line)
                op = line.split(' ')[0]
                if self.hard_error and not self.hard_error_sent:
                    # A hard error starts between two requests: the root prints it unsolicited.
                    os.write(self.fd, f'TET ERROR {self.hard_error}\r\n'.encode())
                    self.hard_error_sent = True
                if op.startswith('sync'):
                    if self.lose_syncs:
                        self.lose_syncs -= 1
                        continue
                    for late in self.late: os.write(self.fd, (late + '\n').encode())
                    self.late = []
                    # As for any verb it does not know; the admin puts its console back in step with one.
                    os.write(self.fd, f'TET ERROR {op}: unknown command\n'.encode())
                    continue
                if op == self.unplug_at:
                    self.unplug_at, self.silent = None, True
                    if op != 'create': continue
                if self.oversized_log:
                    os.write(self.fd, b'L' * 9000 + b'\n')
                    continue
                if self.fail == op:
                    continue  # Simulate lost acknowledgment, including a late reply in tests.
                if self.reject == op:
                    os.write(self.fd, f'TET ERROR {op}: {self.reject_reason}\n'.encode())
                    continue
                if op == 'games':
                    _, index, version = line.split()
                    if version != '-' and int(version, 16) != self.version:
                        os.write(self.fd, b'TET ERROR games: library changed\n')
                        continue
                    games = [(key, data) for key, data in self.objects.items() if data[:1] == b'G']
                    index = int(index, 16)
                    item = games[index] if index < len(games) else (0, b'')
                    os.write(self.fd, f'TET OK games {self.version:x} {item[0]:x} {len(item[1]):x}\n'.encode())
                    continue
                if op == 'read':
                    _, key, offset, count = line.split()
                    data = self.objects[int(key, 16)]
                    chunk = data[int(offset, 16):int(offset, 16) + int(count, 16)]
                    if self.corrupt_read and chunk: chunk = bytes([chunk[0] ^ 1]) + chunk[1:]
                    os.write(self.fd, f'TET OK read {len(data):x} {chunk.hex() or "-"}\n'.encode())
                    continue
                if op in ('device', 'fields', 'encounters'):
                    os.write(self.fd, (self.view(op, int(line.split()[1], 16)) + '\n').encode())
                    continue
                if op == 'status':
                    reply = f'TET STATUS mac=020000000001 root=1 seq={self.seq} session={self.session:016x} run={self.run:016x} running={self.running} error={self.hard_error or "none"} uptime=1234'
                else:
                    value = 0
                    if op == 'data':
                        self.staging += bytes.fromhex(line[5:])
                        value = len(self.staging)
                    elif op == 'put':
                        value = int.from_bytes(hashlib.sha256(self.staging).digest()[:8], 'big')
                        self.objects[value] = self.staging
                        self.version += 1
                        self.staging = b''
                        if self.wrong_hash:
                            value += 1
                    elif op == 'has':
                        value = int(line[4:], 16) in self.objects
                    elif op == 'create':
                        assert int(line[7:], 16) in self.objects
                        self.nonce += 1
                        games = [key for key, data in self.objects.items() if data[:1] == b'G']
                        data = b'N' + struct.pack('<QQQQBB', self.nonce, games[-1] if games else 1, int(line[7:], 16), 0x020000000001, 1, 0)
                        self.session = int.from_bytes(hashlib.sha256(data).digest()[:8], 'big')
                        self.objects[self.session] = data
                        self.version += 1
                        self.seq += 1
                        self.run = self.seq
                        self.hard_error = None
                        for d in self.devices: d['broken'] = False  # A new run follows everyone anew.
                        self.running = 0
                        value = self.session
                    elif op in ('start', 'pause'):
                        self.running = 0 if self.wrong_state else int(op == 'start')
                        self.seq += 1
                    else:
                        raise AssertionError(line)
                    reply = f'TET OK {op} {value:x}'
                # Fragment the reply and interleave ordinary ESP diagnostic lines.
                if self.silent: continue
                data = ('I (234) esp: ordinary log\r\n' + reply + '\r\n').encode()
                for part in (data[:17], data[17:]):
                    os.write(self.fd, part)

    def unplug(self):
        """Pulls the cable: the admin's terminal is gone. `plug` gives the path of the new one."""
        self.silent = True
        for fd in (self.slave, self.fd):
            if fd >= 0: os.close(fd)
        self.fd = self.slave = -1

    def plug(self):
        self.unplug()
        self.fd, self.slave = pty.openpty()
        self.staging, self.silent, self.unplug_at = b'', False, None
        return os.ttyname(self.slave)

    def view(self, op, argument):
        if not self.devices or not self.session:
            return f"TET ERROR {op}: no full root's views are loaded"
        if op == 'device':
            count = len(self.devices)
            if argument >= count: return f'TET OK device {count:x} 0'
            d = self.devices[argument]
            ms = int((time.monotonic() - d['at']) * 1000) if 'at' in d else d['heard']
            heard = '-' if ms is None else format(ms, 'x')
            return f"TET OK device {count:x} {d['id']:x} {d['class']:x} {d['kind']} 9 {heard} {int(d['broken'])} {d['values'] or '-'}"
        if op == 'fields':
            fields = self.fields.get(argument, [])
            return f"TET OK fields {argument:x} {len(fields):x} 0 {','.join(fields) or '-'}"
        newest = len(self.encounters)
        oldest = max(min(1, newest), newest - 63)
        entries = [f'{i:x}.{a:x}.{b:x}.{kind}.0' for i, (a, b, kind) in enumerate(self.encounters, 1) if i > argument and i >= oldest][:16]
        return f"TET OK encounters {newest:x} {oldest:x} {','.join(entries) or '-'}"
