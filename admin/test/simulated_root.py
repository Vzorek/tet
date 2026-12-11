"""A simulated root on a pseudo-terminal, answering the console as the firmware does: for root_service.py and try_page.py."""
import hashlib
import os
import pty
import select
import struct
import threading
import time

def parse_setup(data):
    """The name, the revision and the devices of an encoded setup (tet/docs/distribution.md), and where its devices begin."""
    at = 1
    def get(n):
        nonlocal at
        at += n
        return int.from_bytes(data[at - n:at], 'little')
    def string(n):
        size = get(n)
        get(size)
        return data[at - size:at].decode()
    name, revision, _ = string(2), get(4), string(2)
    get(8 * get(1))
    for _ in range(get(2)):
        match = get(1)
        if match & 5: get(6)
        if match & 2: string(1)
        if match & 8: get(1)
        if match & 16: get(2)
        string(1)
        get(8 * get(1))
    start, devices = at, {}
    for _ in range(get(1)):
        mac, has = get(6), get(1)
        devices[mac] = dict(link=string(1) if has & 1 else None, place=(string(1), get(2), get(2)) if has & 2 else None, nickname=string(1) if has & 4 else '')
    return name, revision, devices, start

def with_devices(data, revision, devices):
    """An encoded setup as that revision, saying that of devices."""
    string = lambda text: bytes([len(text.encode())]) + text.encode()
    name, _, _, start = parse_setup(data)
    at = 3 + len(name.encode())
    out = data[:at] + revision.to_bytes(4, 'little') + data[at + 4:start] + bytes([len(devices)])
    for mac, d in sorted(devices.items()):
        out += mac.to_bytes(6, 'little') + bytes([(d['link'] is not None) + 2 * bool(d['place']) + 4 * bool(d['nickname'])])
        if d['link'] is not None: out += string(d['link'])
        if d['place']: out += string(d['place'][0]) + struct.pack('<HH', *d['place'][1:])
        if d['nickname']: out += string(d['nickname'])
    return out

def same(a, b):
    """Whether two setups are of the same name and game."""
    size = lambda data: 3 + int.from_bytes(data[1:3], 'little')
    part = lambda data: (data[:size(data)], data[size(data) + 4:size(data) + 6 + int.from_bytes(data[size(data) + 4:size(data) + 6], 'little')])
    return part(a) == part(b)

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
        self.setup = 0  # The session's.
        self.started = False
        self.classes, self.types = [], {}  # The game's classes by index; and per device type, those that can be linked to it.
        self.waiting = {}  # Devices without a class, by id: dicts of type, name, at (time.monotonic).
        self.joining = {}  # Those that were given one, by id: when they join (time.monotonic).
        self.guests = {}  # The card on a device's reader, by the device's id: dicts of id, class, colour, marking, at (time.monotonic).
        self.guest_words = True  # Not: from before the console said so.
        self.params = []  # The game's runtime params: lists of name, value, min, max.
        self.shared = []  # The game's shared values. An organizer's change past 1000 is refused.
        self.changes = 0  # How often the organizer changed them.
        self.conflicts = []  # Dicts of device, time, at (time.monotonic), class, event, value, test, bound, severity, merge, state and perhaps fix (SLOT:VALUE,… or same).
        self.blinked = []
        self.relinked = False
        self.old_console = False  # From before linking: it knows neither `devices` nor `drop`.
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
                if op in ('devices', 'classes', 'link', 'unlink', 'blink'):
                    os.write(self.fd, (f'TET ERROR {op}: unknown command' if self.old_console else self.linking(op, line.split()[1:])).encode() + b'\n')
                    continue
                if op in ('params', 'param'):
                    os.write(self.fd, (f'TET ERROR {op}: unknown command' if self.old_console else self.param(op, line.split()[1:])).encode() + b'\n')
                    continue
                if op in ('share', 'conflicts'):
                    lines = [f'TET ERROR {op}: unknown command'] if self.old_console else self.sharing(op, line.split()[1:])
                    os.write(self.fd, ''.join(f'{each}\r\n' for each in ['I (235) esp: ordinary log', *lines]).encode())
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
                    elif op == 'drop' and self.old_console:
                        os.write(self.fd, b'TET ERROR drop: unknown command\n')
                        continue
                    elif op == 'drop':
                        self.staging = b''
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
                        value, older = int(line[7:], 16), self.newer(int(line[7:], 16))
                        if older:
                            os.write(self.fd, f'TET ERROR create: {older}\n'.encode())
                            continue
                        value = self.create(value)
                    elif op in ('start', 'pause'):
                        self.running = 0 if self.wrong_state else int(op == 'start')
                        self.started = True
                        self.seq += 1
                    else:
                        raise AssertionError(line)
                    reply = f'TET OK {op} {value:x}'
                # Fragment the reply and interleave ordinary ESP diagnostic lines.
                if self.silent: continue
                data = ('I (234) esp: ordinary log\r\n' + reply + '\r\n').encode()
                for part in (data[:17], data[17:]):
                    os.write(self.fd, part)

    def create(self, setup):
        assert setup in self.objects
        self.nonce += 1
        games = [key for key, data in self.objects.items() if data[:1] == b'G']
        data = b'N' + struct.pack('<QQQQBB', self.nonce, games[-1] if games else 1, setup, 0x020000000001, 1, 0)
        self.session = int.from_bytes(hashlib.sha256(data).digest()[:8], 'big')
        self.objects[self.session] = data
        self.version += 1
        self.seq += 1
        self.run = self.seq
        self.setup, self.started, self.running, self.hard_error = setup, False, 0, None
        for d in self.devices: d['broken'] = False  # A new run follows everyone anew.
        return self.session

    def newer(self, setup):
        """Why no session is made of a setup: one of its name and game is newer."""
        if self.old_console or self.objects[setup][:1] != b'S': return ''
        name = parse_setup(self.objects[setup])[0]
        revision, key = max((parse_setup(data)[1], key) for key, data in self.objects.items() if data[:1] == b'S' and same(data, self.objects[setup]))
        return '' if key == setup else f'setup {name} is not the newest here: revision {revision} is {key:016x}'

    def current(self):
        """The newest revision of the session's setup: its id, revision and devices."""
        all = [(parse_setup(data)[1], key) for key, data in self.objects.items() if data[:1] == b'S' and same(data, self.objects[self.setup])]
        revision, key = max(all)
        return key, revision, parse_setup(self.objects[key])[2]

    def linking(self, op, words):
        if not self.session: return f'TET ERROR {op}: no session is loaded'
        for mac in [mac for mac, at in self.joining.items() if at < time.monotonic()]:
            del self.joining[mac]
            was, link = self.waiting.pop(mac, {}), self.current()[2].get(mac, {}).get('link')
            if link: self.devices.append({**was, 'id': mac, 'class': self.classes.index(link), 'kind': 'member', 'at': time.monotonic(), 'broken': False, 'values': '0,1'})
        key, revision, said = self.current()
        if op == 'classes':
            found = self.types.get(words[0], []) if words else [name for name in self.classes if name not in ('root', 'parcel')]
            return f"TET OK classes {words[0] if words else '-'} {','.join(found) or '-'}"
        playing = {d['id']: d for d in self.devices if d['kind'] != 'guest'}
        ids = sorted({*playing, *self.waiting, *said})
        if op == 'devices':
            index, head = int(words[0], 16), f'TET OK devices {len(ids):x} {key:016x} {int(self.started)}'
            if index >= len(ids): return head + ' 0'
            mac, hex_ = ids[index], lambda text: text.encode().hex() or '-'
            d, w, p = said.get(mac, {}), self.waiting.get(mac), playing.get(mac)
            state = 'joined' if p else 'linked' if d.get('link') else 'waiting' if w else 'known'
            klass = self.classes[p['class']] if p else d.get('link') or '-'
            heard = format(int((time.monotonic() - w['at']) * 1000), 'x') if w else '-'
            place = d.get('place') or ('', 0, 0)
            return f"{head} {mac:012x} {state} {klass} {(w or p or {}).get('type', '-')} {heard} {(w or p or {}).get('name', '-')} {hex_(place[0])} {place[1]:x} {place[2]:x} {hex_(d.get('nickname', ''))}" + self.guest(mac)
        klass, macs = (words[0], words[1:]) if op == 'link' else ('', words)
        macs = [int(mac, 16) for mac in macs]
        if op == 'blink':
            self.blinked += macs
            return f'TET OK blink {len(macs):x}'
        if klass and klass not in self.classes: return f'TET ERROR link: class {klass} cannot be linked'
        reload = False
        for mac in macs:
            text = f'device {mac:012x}'
            if mac not in ids: return f'TET ERROR {op}: {text} is not known'
            kind = (self.waiting.get(mac) or playing.get(mac) or {}).get('type')
            if klass and kind and klass not in self.types.get(kind, []): return f'TET ERROR {op}: {text}: class {klass} has no device adapter for {kind}'
            if mac in playing and self.classes[playing[mac]['class']] != klass:
                if self.started: return f'TET ERROR {op}: {text} plays already: the game has started'
                reload = True
        for mac in macs:
            said.setdefault(mac, dict(link=None, place=None, nickname=''))['link'] = klass
            if mac not in playing: self.joining[mac] = time.monotonic() + 2
            elif klass: playing[mac]['class'] = self.classes.index(klass)
            else:
                self.devices.remove(playing[mac])
                self.waiting[mac] = dict(type=playing[mac].get('type', '-'), name=playing[mac].get('name', '-'), at=time.monotonic())
        data = with_devices(self.objects[key], revision + 1, said)
        key = int.from_bytes(hashlib.sha256(data).digest()[:8], 'big')
        self.objects[key] = data
        self.version += 1
        self.relinked = reload
        return f'TET OK {op} {self.create(key) if reload else 0:x}'

    def param(self, op, words):
        if not self.session: return f'TET ERROR {op}: no session is loaded'
        if op == 'params':
            found = self.params[int(words[0]):][:1]
            return ' '.join(map(str, ['TET OK params', len(self.params), *(found[0] if found else [])]))
        found = [p for p in self.params if p[0] == words[0]]
        if not found: return f'TET ERROR param: the game has no runtime param {words[0]}'
        name, _, low, high = found[0]
        if not low <= int(words[1]) <= high: return f'TET ERROR param: {name} is from {low} through {high}'
        found[0][1] = int(words[1])
        self.seq += 1
        return f'TET OK param {name} {words[1]}'

    def sharing(self, op, words):
        lines = []
        if op == 'share' and not words:
            return [f'TET SHARED {slot} {value}' for slot, value in enumerate(self.shared)] + [f'TET OK share {self.changes:x}']
        if op == 'share':
            assert words[0] == 'after'
            if int(words[1], 16) != self.changes: return ['TET ERROR share: the organizer made another change since']
            slot, amount = int(words[3]), int(words[4])
            value = amount if words[2] == 'set' else self.shared[slot] + amount
            if words[2] == 'set' and value > 1000: return [f'TET ERROR share: value {slot} is through 1000']
            self.shared[slot] = min(value, 1000)
            self.changes += 1
            self.seq += 1
            return (['TET INVARIANT invariant "alive" does not hold'] if value <= 0 else []) + [f'TET OK share {self.changes:x}']
        if words:
            found = [c for c in self.conflicts if f"{c['device']:012x} {c['time']}" == ' '.join(words[1:])]
            if not found or (words[0] == 'apply' and not (found[0]['merge'] and found[0]['state'] == 'open')): return ['TET ERROR conflicts: there is no such conflict to decide']
            # Two of one moment are decided as one.
            for c in found:
                if words[0] == 'apply': c['state'] = 'merged'
                else: self.conflicts.remove(c)
            self.seq += 1
        else:
            for c in self.conflicts:
                ago = int((time.monotonic() - c['at']) * 1000)
                lines.append(f"TET CONFLICT {c['device']:012x} {c['time']} {ago} {c['class']} {c['event']} {c['value']} {c['test']} {c['bound']} {c['severity']} {'merge' if c['merge'] else 'none'} {c['state']} {c.get('fix', '-')}")
        return [*lines, f"TET OK conflicts {sum(c['state'] == 'open' for c in self.conflicts):x}"]

    def guest(self, mac):
        if not self.guest_words: return ''
        g = self.guests.get(mac)
        if not g or time.monotonic() - g['at'] > 150: return ' - - - - -'
        number = lambda value: '-' if value is None else format(value, 'x')
        return f" {g['id']:012x} {g.get('class') or '-'} {number(g.get('colour'))} {number(g.get('marking'))} {int((time.monotonic() - g['at']) * 1000):x}"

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
