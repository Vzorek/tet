"""A simulated root on a pseudo-terminal, answering the console as the firmware does: for root_service.py and try_page.py."""
import hashlib
import os
import pathlib
import pty
import re
import select
import struct
import threading
import time

SETUP, NOTES = 0x5345545500000000, 0x4e4f544500000000

def stored_id(data):
    """The library id of an encoded object (docs/storage.md): a game's hash, or the number of a setup or of its notes."""
    if data[:1] in (b'S', b'D'):
        return (SETUP if data[:1] == b'S' else NOTES) | int.from_bytes(data[3:5], 'little')
    return int.from_bytes(hashlib.sha256(data).digest()[:8], 'big')

def parse_notes(data):
    """What the root's notes say of devices (docs/sessions.md), by MAC."""
    at = 5  # After 'D', the format version and the setup number.
    def get(n):
        nonlocal at
        at += n
        return int.from_bytes(data[at - n:at], 'little')
    def string():
        size = get(1)
        get(size)
        return data[at - size:at].decode()
    devices = {}
    for _ in range(get(2)):
        mac, has = get(6), get(1)
        devices[mac] = dict(link=string() if has & 1 else None, place=(string(), get(2), get(2)) if has & 2 else None, nickname=string() if has & 4 else '')
    return devices

def encode_notes(number, devices):
    """The root's notes of setup `number`, saying that of devices."""
    string = lambda text: bytes([len(text.encode())]) + text.encode()
    out = b'D' + FORMAT.to_bytes(2, 'little') + number.to_bytes(2, 'little') + len(devices).to_bytes(2, 'little')
    for mac, d in sorted(devices.items()):
        out += mac.to_bytes(6, 'little') + bytes([(d['link'] is not None) + 2 * bool(d['place']) + 4 * bool(d['nickname'])])
        if d['link'] is not None: out += string(d['link'])
        if d['place']: out += string(d['place'][0]) + struct.pack('<HH', *d['place'][1:])
        if d['nickname']: out += string(d['nickname'])
    return out


# The format version of this Tet, as include/bricks/tet/format.hpp says it (docs/storage.md#format-version).
FORMAT = int(re.search(r'format_version = (\d+);', (pathlib.Path(__file__).resolve().parents[2] /
                                                    'include/bricks/tet/format.hpp').read_text()).group(1))

class Root:
    def __init__(self):
        self.fd, self.slave = pty.openpty()
        self.stop = False
        self.commands = []
        self.staging = b''
        self.objects = {}
        self.version = 0
        self.session = 0
        self.seq = 0
        self.game = 0
        self.running = 0
        self.provisioning = 0
        self.root = 1  # 0: an ordinary device, until `root 1 now`.
        self.format = FORMAT  # The format version its firmware says; None: older firmware that says none.
        self.corrected = []  # The `correct` lines the organizer sent.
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
        self.setup = 0  # The session's setup's number.
        self.started = False
        self.classes, self.types = [], {}  # The game's classes by index; and per device type, those that can be linked to it.
        self.waiting = {}  # Devices without a class, by id: dicts of type, name, at (time.monotonic).
        self.joining = {}  # Those that were given one, by id: when they join (time.monotonic).
        self.guests = {}  # The card on a device's reader, by the device's id: dicts of id, class, colour, marking, at (time.monotonic).
        self.markers = {}  # A device's own colour and marking, by MAC.
        self.params = []  # The game's runtime params: lists of name, value, min, max.
        self.shared = []  # The game's shared values. An organizer's change past 1000 is refused.
        self.changes = 0  # How often the organizer changed them.
        self.conflicts = []  # Dicts of device, time, at (time.monotonic), class, event, value, test, bound, severity, merge, state and perhaps fix (SLOT:VALUE,… or same).
        self.blinked = []
        self.old_console = False  # From before linking: it knows neither `devices` nor `drop`.
        self.encounters = []  # (device, neighbor, kind)
        # The game's schedule (docs/sessions.md#the-games-schedule): dicts of action, clock, s, prepared; and per session, each step's
        # state (waiting, prepared or done) with its time, and the timeline's starts, pauses, cancels and marks as `timeline` lists them.
        self.plan, self.steps, self.timeline = [], [], []
        self.clock = time.monotonic()  # When the session's clock was 0.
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
                    if self.corrupt_read and chunk: chunk = chunk[:-1] + bytes([chunk[-1] ^ 1])
                    os.write(self.fd, f'TET OK read {len(data):x} {chunk.hex() or "-"}\n'.encode())
                    continue
                if op in ('devices', 'classes', 'link', 'unlink', 'blink'):
                    os.write(self.fd, (f'TET ERROR {op}: unknown command' if self.old_console else self.linking(op, line.split()[1:])).encode() + b'\n')
                    continue
                if op in ('params', 'param'):
                    os.write(self.fd, (f'TET ERROR {op}: unknown command' if self.old_console else self.param(op, line.split()[1:])).encode() + b'\n')
                    continue
                if op == 'correct':
                    words = line.split()[1:]
                    lines = ['TET ERROR correct: values are set only in provisioning'] if not self.provisioning else [f'TET OK correct {len(self.corrected) + 1:x}']
                    if self.provisioning: self.corrected.append(words)
                    os.write(self.fd, ''.join(f'{each}\r\n' for each in lines).encode())
                    continue
                if op in ('share', 'conflicts'):
                    lines = [f'TET ERROR {op}: unknown command'] if self.old_console else self.sharing(op, line.split()[1:])
                    os.write(self.fd, ''.join(f'{each}\r\n' for each in ['I (235) esp: ordinary log', *lines]).encode())
                    continue
                if op in ('device', 'fields', 'encounters'):
                    os.write(self.fd, (self.view(op, int(line.split()[1], 16)) + '\n').encode())
                    continue
                if line == 'root 1 now':
                    self.root = 1
                    os.write(self.fd, b'TET ROLE root=1\r\nTET OK root 1\r\n')
                    continue
                if op in ('schedule', 'timeline', 'next', 'skip', 'cancel') or (op in ('start', 'pause') and len(line.split()) > 1):
                    lines = self.scheduling(op, line.split()[1:])
                    os.write(self.fd, ''.join(f'{each}\r\n' for each in ['I (236) esp: ordinary log', *lines]).encode())
                    continue
                if op == 'status':
                    self.arrive()
                    said = '' if self.format is None else f' format={self.format}'
                    reply = f'TET STATUS mac=020000000001 root={self.root}{said} capability=full seq={self.seq} session={self.session:08x} setup={self.setup:04x} game={self.game:016x} running={self.running} started={int(self.started)} provisioning={self.provisioning} clock={int(bool(self.session))} time={self.now()} error={self.hard_error or "none"} uptime=1234'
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
                        value = stored_id(self.staging)
                        self.objects[value] = self.staging
                        self.version += 1
                        self.staging = b''
                        if self.wrong_hash:
                            value += 1
                    elif op == 'has':
                        value = int(line[4:], 16) in self.objects
                    elif op == 'create':
                        value = self.create(int(line[7:], 16))
                    elif op == 'provision':
                        if self.running:
                            os.write(self.fd, b'TET ERROR provision: provisioning begins only while the session is paused\n')
                            continue
                        self.provisioning = int(line.split()[1] == 'on')
                        self.seq += 1
                    elif op == 'start' and self.provisioning:
                        os.write(self.fd, b'TET ERROR start: leave provisioning first\n')
                        continue
                    elif op in ('start', 'pause'):
                        self.running = 0 if self.wrong_state else int(op == 'start')
                        self.timeline.append(dict(kind=op, time=self.now()))
                        self.prepare()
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

    def create(self, number):
        assert SETUP | number in self.objects
        games = [key for key, data in self.objects.items() if data[:1] == b'G']
        self.session = self.seq + 1
        self.seq += 1
        self.game = games[-1] if games else 1
        self.setup, self.started, self.running, self.hard_error = number, False, 0, None
        self.clock, self.timeline = time.monotonic(), []
        self.steps = [dict(state='waiting', at=None, entry=None) for _ in self.plan]
        for d in self.devices: d['broken'] = False  # A new session follows everyone anew.
        return self.session

    def current(self):
        """What the root's notes of the session's setup say of devices."""
        data = self.objects.get(NOTES | self.setup)
        return parse_notes(data) if data else {}

    def note(self, said):
        """Stores the root's notes of the session's setup."""
        said = {mac: d for mac, d in said.items() if d['link'] or d['place'] or d['nickname']}
        self.objects[NOTES | self.setup] = encode_notes(self.setup, said)
        self.version += 1

    def linking(self, op, words):
        if not self.session: return f'TET ERROR {op}: no session is loaded'
        for mac in [mac for mac, at in self.joining.items() if at < time.monotonic()]:
            del self.joining[mac]
            was, link = self.waiting.pop(mac, {}), self.current().get(mac, {}).get('link')
            if link: self.devices.append({**was, 'id': mac, 'class': self.classes.index(link), 'kind': 'member', 'at': time.monotonic(), 'broken': False, 'values': '0,1'})
        said = self.current()
        if op == 'classes':
            found = self.types.get(words[0], []) if words else [name for name in self.classes if name not in ('root', 'parcel')]
            return f"TET OK classes {words[0] if words else '-'} {','.join(found) or '-'}"
        playing = {d['id']: d for d in self.devices if d['kind'] != 'guest'}
        ids = sorted({*playing, *self.waiting, *said})
        if op == 'devices':
            index, head = int(words[0], 16), f'TET OK devices {len(ids):x} {self.setup:04x} {int(self.started)}'
            if index >= len(ids): return head + ' 0'
            mac, hex_ = ids[index], lambda text: text.encode().hex() or '-'
            d, w, p = said.get(mac, {}), self.waiting.get(mac), playing.get(mac)
            state = 'joined' if p else 'linked' if d.get('link') else 'waiting' if w else 'known'
            klass = self.classes[p['class']] if p else d.get('link') or '-'
            heard = format(int((time.monotonic() - w['at']) * 1000), 'x') if w else '-'
            place = d.get('place') or ('', 0, 0)
            return f"{head} {mac:012x} {state} {klass} {(w or p or {}).get('type', '-')} {heard} {(w or p or {}).get('name', '-')} {hex_(place[0])} {place[1]:x} {place[2]:x} {hex_(d.get('nickname', ''))}" + self.guest(mac) + self.marker(mac)
        klass, macs = (words[0], words[1:]) if op == 'link' else ('', words)
        macs = [int(mac, 16) for mac in macs]
        if op == 'blink':
            self.blinked += macs
            return f'TET OK blink {len(macs):x}'
        if klass and klass not in self.classes: return f'TET ERROR link: class {klass} cannot be linked'
        for mac in macs:
            text = f'device {mac:012x}'
            if mac not in ids: return f'TET ERROR {op}: {text} is not known'
            kind = (self.waiting.get(mac) or playing.get(mac) or {}).get('type')
            if klass and kind and klass not in self.types.get(kind, []): return f'TET ERROR {op}: {text}: class {klass} has no device adapter for {kind}'
        for mac in macs:
            said.setdefault(mac, dict(link=None, place=None, nickname=''))['link'] = klass
            if mac not in playing: self.joining[mac] = time.monotonic() + 2
            elif klass:
                # The device starts its new class over.
                if self.classes[playing[mac]['class']] != klass: playing[mac].update({'class': self.classes.index(klass), 'values': '0,1', 'restarted': True})
            else:
                self.devices.remove(playing[mac])
                self.waiting[mac] = dict(type=playing[mac].get('type', '-'), name=playing[mac].get('name', '-'), at=time.monotonic())
        self.note(said)
        return f'TET OK {op} {len(macs):x}'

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

    def now(self):
        """The session's clock, in ms."""
        return int((time.monotonic() - self.clock) * 1000)

    def arrive(self):
        """Scheduled starts and pauses whose time came take effect; a prepared step's is that step done."""
        for e in self.timeline:
            if e.get('at') is not None and not e.get('cancelled') and not e.get('arrived') and e['at'] <= self.now():
                e['arrived'], self.running = True, int(e['kind'] == 'start')
                self.started, self.seq = True, self.seq + 1
                if e.get('step') is not None: self.steps[e['step']].update(state='done', at=e['at'])

    def prepare(self):
        """Once started, a prepared step by game time or since the start is a scheduled entry, by the clock of now (a simple model)."""
        for i, (step, plan) in enumerate(zip(self.steps, self.plan)):
            if step['state'] == 'waiting' and plan['prepared'] and plan['clock'] != 'after' and self.running:
                self.timeline.append(dict(kind=plan['action'], time=self.now(), at=self.now() + plan['s'] * 1000, step=i))
                step.update(state='prepared', at=self.timeline[-1]['at'], entry=len(self.timeline) - 1)

    def mark(self, step, cancel=True):
        """Step `step` done now, its scheduled entry cancelled."""
        if cancel and self.steps[step]['entry'] is not None:
            self.timeline[self.steps[step]['entry']]['cancelled'] = True
            self.timeline.append(dict(kind='cancel', time=self.now(), target=self.steps[step]['entry']))
        self.timeline.append(dict(kind='done', time=self.now(), target=step))
        self.steps[step].update(state='done', at=self.now(), entry=None)

    def scheduling(self, op, words):
        if not self.session: return [f'TET ERROR {op}: no session is loaded']
        self.arrive()
        if op == 'schedule':
            state = lambda s: 'waiting' if s['state'] == 'waiting' else f"{s['state']} {s['at']}"
            return [f"TET STEP {i:x} {p['action']} {p['clock']} {p['s']} {int(p['prepared'])} {state(s)}" for i, (p, s) in enumerate(zip(self.plan, self.steps))] + [f'TET OK schedule {len(self.plan):x}']
        if op == 'timeline':
            def more(e):
                if e['kind'] in ('cancel', 'done'): return f" {e['target']:x}"
                return '' if e.get('at') is None else f" {e['at']}" + ('' if e.get('step') is None else f" step {e['step']:x}")
            return [f"TET ENTRY {i:x} {e['kind']} {e['time']}{more(e)}{' cancelled' if e.get('cancelled') else ''}" for i, e in enumerate(self.timeline)] + [f'TET OK timeline {len(self.timeline):x}']
        if self.provisioning: return [f'TET ERROR {op}: not in provisioning']
        self.seq += 1
        if op in ('start', 'pause'):
            self.timeline.append(dict(kind=op, time=self.now(), at=self.now() + int(words[0].lstrip('+')) * 1000))
            return [f'TET OK {op} {len(self.timeline) - 1:x}']
        if op == 'next':
            ready = sorted((s['at'], i) for i, s in enumerate(self.steps) if s['state'] == 'prepared')
            if not ready: return ['TET ERROR next: no prepared step of the schedule waits']
            step = ready[0][1]
            self.mark(step)
            if self.plan[step]['action'] in ('start', 'pause') and self.running != int(self.plan[step]['action'] == 'start'):
                self.running = int(self.plan[step]['action'] == 'start')
                self.timeline.insert(len(self.timeline) - 1, dict(kind=self.plan[step]['action'], time=self.timeline[-1]['time']))
            return [f'TET OK next {step:x}']
        n = int(words[0], 16)
        if op == 'skip':
            if n >= len(self.steps): return ['TET ERROR skip: the schedule has no such step']
            if self.steps[n]['state'] == 'done': return ['TET ERROR skip: that step was done already']
            self.mark(n)
            return ['TET OK skip 0']
        e = self.timeline[n] if n < len(self.timeline) else {}
        if e.get('at') is None or e.get('cancelled'): return ['TET ERROR cancel: that is no scheduled start or pause']
        if e.get('arrived'): return ['TET ERROR cancel: that entry took effect already']
        e['cancelled'] = True
        self.timeline.append(dict(kind='cancel', time=self.now(), target=n))
        if e.get('step') is not None: self.mark(e['step'], cancel=False)
        return ['TET OK cancel 0']

    def marker(self, mac):
        m = self.markers.get(mac)
        return f' {m[0]:x} {m[1]:x}' if m else ' - -'

    def guest(self, mac):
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
            return f"TET OK device {count:x} {d['id']:012x} {d['class']:x} {d['kind']} 9 {heard} {int(d['broken'])} {d['values'] or '-'}"
        if op == 'fields':
            fields = self.fields.get(argument, [])
            return f"TET OK fields {argument:x} {len(fields):x} 0 {','.join(fields) or '-'}"
        newest = len(self.encounters)
        oldest = max(min(1, newest), newest - 63)
        entries = [f'{i:x}.{a:012x}.{b:012x}.{kind}.0' for i, (a, b, kind) in enumerate(self.encounters, 1) if i > argument and i >= oldest][:16]
        return f"TET OK encounters {newest:x} {oldest:x} {','.join(entries) or '-'}"
