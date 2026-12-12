"""Starts the organizer's page against a simulated root, in one of the workflows' situations (docs/admin-internals.md).

    python3 admin/test/try_page.py [SCENARIO] [--port 8787] [--lan]

Builds the service on first use (under ~/.cache/bricks-admin-try). Open the printed addresses: the page, and the
controls, which unplug the root, break a device and so on while you use the page. Ctrl-C ends it; nothing is kept.
With --lan other computers on the network can open both too, without a password.
"""
import argparse
import contextlib
import hashlib
import http.client
import http.server
import json
import os
import pathlib
import random
import signal
import socket
import subprocess
import tempfile
import threading
import time
from urllib.parse import parse_qs, urlencode

from simulated_root import Root

admin = pathlib.Path(__file__).resolve().parents[1]
scenarios = {
    'ready': 'a game ready to play; once it is on the root, devices join one by one, meet, move and are switched off (W1, W2, W4, W5, W10, W14-W16)',
    'empty': 'nothing prepared and nothing on the root (W1, W3)',
    'device': 'an ordinary device at the USB instead of the root: picked under Prepare, the page asks before it makes it the root',
    'no-root': 'a game ready to play, but the service has no root; Replug in the controls plugs one in (W6)',
    'unplug': 'the root is unplugged while the setup is being sent (W6)',
    'lost-create': 'the root creates the session but is unplugged before it answers (W6)',
    'no-game': 'the root does not have the game; its file is printed (W7)',
    'old-game': 'the root has revision 6 of the game; the file printed is revision 7 (W7)',
    'refused': 'the root refuses the setup: a value the game needs is missing (W3)',
    'other-session': 'a helper’s game, unknown to this workspace, is running (W8)',
    'running': 'a game running: 3 pinned devices, 9 that move between them, a late joiner, and one switched off for a while (W9, W10, W13, W14, W16-W19)',
    'fifty': 'the same with 50 devices (W9, W11)',
    'linking': 'a game ready on the root, whose devices wait for a class: two kinds of them, some linked already, one off',
    'hundred': 'the same with 100 devices (W9, W11)',
    'rows': 'a game running whose setup gives values to two devices that have not come',
    'device-error': 'a game running with 6 devices standing still; one device cannot be followed any more, one is silent (W12)',
    'session-error': 'a game running; the whole session has stopped with StorageFull (W12)',
}
parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter,
                                 epilog='\n'.join(f'  {name:13} {text}' for name, text in scenarios.items()))
parser.add_argument('scenario', nargs='?', default='ready', choices=scenarios)
parser.add_argument('--port', type=int, default=8787, help='the page; the controls are on the next port')
parser.add_argument('--service', help='an admin-service already built')
parser.add_argument('--web', default=str(admin / 'web'), help="the page's files; give a Wasm build's web/ for ?mode=browser")
parser.add_argument('--lan', nargs='?', const='auto', metavar='ADDRESS',
                    help="let other computers open it, at this computer's ADDRESS on the network (found by itself if left out)")
args = parser.parse_args()

def lan_address():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:  # Only asks the system for the route: UDP's connect sends nothing.
        probe.connect(('192.0.2.1', 9))
        return probe.getsockname()[0]
address = '127.0.0.1' if not args.lan else lan_address() if args.lan == 'auto' else args.lan

cache = pathlib.Path.home() / '.cache/bricks-admin-try'
cache.mkdir(parents=True, exist_ok=True)
if not args.service:
    with open(cache / 'build.log', 'w') as log:
        subprocess.run(['cmake', '-S', admin, '-B', cache / 'build'], check=True, stdout=log, stderr=log)
        subprocess.run(['cmake', '--build', cache / 'build', '-j4', '--target', 'admin-service'], check=True, stdout=log, stderr=log)
    args.service = str(cache / 'build/admin-service')

# TET's golden package under the name "routing": it installs and describes itself, but its code is not run here.
golden = bytes.fromhex((admin.parent / 'test/fixtures/package-golden.hex').read_text().strip())
# Its classes player and root, a third after the root's likeness, so that there is something to choose from, and one for guests.
def package(revision):
    count, root, end = golden.index(b'\6\0player') - 2, golden.index(b'\4\0root'), golden.index(b'R\3\0') + 1
    guest = b'\6\0parcel\4' + b'\1\0\0\0\0' + b'\0' + b'\1\0\0\0x'
    classes = b'\4\0' + golden[count + 2:end] + b'\7\0courier\2' + golden[root + 7:end] + guest
    return b'G\7\0routing' + revision.to_bytes(4, 'little') + golden[13:count] + classes + golden[end:]
def object_id(data): return int.from_bytes(hashlib.sha256(data).digest()[:8], 'big')

root = Root()
root.fields = {0: ['20001.1.0.ff', '20002.1.0.3'], 2: ['20001.1.0.ff', '20002.1.0.3']}
root.classes = ['player', 'root', 'courier', 'parcel']
root.params = [['hit', 100, 1, 1000], ['player.rest', 5, 0, 60]]
root.shared = [40, 7]
root.types = {'badge': ['player', 'courier'], 'semaphore': ['courier']}
def wait(*ids):
    """Devices that came without a class."""
    for i in ids: root.waiting[0x020000000000 + i] = dict(type='semaphore' if i % 3 == 0 else 'badge', name=f'box-{i % 16}' if i % 2 else '-', at=time.monotonic())
def names(data):
    return f'TETNAMES1 {hashlib.sha256(data).hexdigest()}\nshared 0 boss_hp\nshared 1 gold\nclass 0 player\nevent 0 1 hit_the_boss\nevent 0 2 buy_a_sword\nvalue 0 {0x20001} score\nvalue 0 {0x20002} team\nlabel 0 {0x20002} 1 Red\nlabel 0 {0x20002} 2 Blue\n'

def populate(count):
    root.devices = [dict(id=0x020000000001, **{'class': 1}, kind='root', heard=None, broken=False, values='')]
    for i in range(count):
        root.devices.append(dict(id=0x020000000010 + i, **{'class': 0}, kind='member', type='badge', heard=(i * 700) % 9000, broken=False, values=f'{i * 3 % 40:x},{i % 2 + 1:x}'))
    ids = [d['id'] for d in root.devices[1:]]
    root.encounters = [(ids[i], ids[i % 2], 'e') for i in range(2, count)][:60]

class Life(threading.Thread):
    """Devices that join, meet, move and go silent. Whenever the root has a new session, `start` of `total` are there and the rest come one by one."""
    def __init__(self, start, total):
        super().__init__(daemon=True)
        self.start_with, self.total, self.session, self.where, self.off, self.random = start, total, None, {}, set(), random.Random(1)

    def join_one(self):
        n = len(root.devices) - 1
        device = dict(id=0x020000000010 + n, **{'class': 0}, kind='member', type='badge', at=time.monotonic(), broken=False, values=f'0,{n % 2 + 1:x}',
                      name=['A', 'LongestName1'][n] if n < 2 else '-')
        root.devices.append(device)
        if n >= 3: self.move(device)

    def move(self, device):
        """The first three devices stand still; the others go from one to another, and one time in three to another that moves."""
        still, moving = root.devices[1:4], [d for d in root.devices[4:] if d is not device and d['id'] not in self.off]
        if not still: return
        old, new = self.where.get(device['id']), self.random.choice(moving if moving and self.random.random() < .33 else still)['id']
        if new == old: return
        if old: root.encounters.append((device['id'], old, 'l'))
        root.encounters.append((device['id'], new, 'e'))
        self.where[device['id']] = new
        score, team = device['values'].split(',')
        device['values'] = f'{int(score, 16) + 1:x},{team}'

    def run(self):
        for tick in range(1 << 30):
            time.sleep(.5)
            if not root.session: continue
            for device in root.waiting.values(): device['at'] = time.monotonic()
            for card in root.guests.values(): card['at'] = time.monotonic()
            if root.session != self.session:
                self.session, self.where, self.off, began = root.session, {}, set(), tick
                root.devices, root.encounters = root.devices[:1], []
                for _ in range(self.start_with): self.join_one()
            age = tick - began
            if len(root.devices) - 1 < self.total and age % (4 if self.start_with == 0 else 40) == 3: self.join_one()
            players = [d for d in root.devices[4:] if d['id'] not in self.off]
            if age == 60 and players: self.off.add(players[0]['id'])
            if age == 300: self.off.clear()
            for d in root.devices[1:]:
                if d['id'] not in self.off and 'at' in d and self.random.random() < .2: d['at'] = time.monotonic()
            if age % 4 == 0 and root.running:
                for _ in range(1 + len(players) // 15):
                    if players: self.move(self.random.choice(players))

def join(): life.join_one()
def swap():
    """The last player breaks and is switched off; another takes its place."""
    life.off.add(root.devices[-1]['id'])
    life.join_one()
def another_waits(): wait(0x40 + len(root.waiting))
def switch_off(): life.off.add(root.devices[-1]['id'])
def switch_on(): life.off.clear()

def install(revision):
    data = package(revision)
    root.objects[object_id(data)] = data
    root.version += 1
    return data

process = None
has_root = True
def start_service(connected=True):
    global process, has_root
    has_root = connected
    process = subprocess.Popen([args.service, workspace, args.web, str(args.port)] + ([link] if connected else []), stdout=subprocess.DEVNULL, env=dict(os.environ, ADMIN_ADDRESS=address))
    for _ in range(100):
        with contextlib.suppress(OSError):
            http.client.HTTPConnection(address, args.port, timeout=.2).connect()
            return
        time.sleep(.05)
    raise SystemExit('The service did not start; is port %d taken?' % args.port)

def stop_service():
    process.terminate()
    process.wait(timeout=10)

def post(path, **fields):
    connection = http.client.HTTPConnection(address, args.port, timeout=15)
    connection.request('POST', path, urlencode(fields), {'Content-Type': 'application/x-www-form-urlencoded', 'X-Bricks-Admin': '1'})
    response = connection.getresponse()
    body = json.loads(response.read())
    if response.status != 200: raise SystemExit(f'{path} {fields.get("op")}: {body}')
    return body

def command(op, **fields):
    seen = post('/api/root', op='status')['observed']
    seen.pop('error')
    return post('/api/root', op=op, **seen, **fields)

def seed():
    rows = '0200000000f1 team=1\n0200000000f2 team=2' if name == 'rows' else ''
    post('/api/workspace', op='save-setup', revision=0, id='', name='Saturday routing', game='routing', assignments=rows)
    post('/api/workspace', op='create-session', revision=1, name='Saturday round', setup='setup-1', seed=1)
    post('/api/workspace', op='save-names', revision=2, names=names(package(7)))
    if life:
        post('/api/workspace', op='save-map', revision=3, id='', name='Forest', image='none')

def run_it(link=True):
    state = post('/api/workspace', op='list')['state']
    session = state['sessions'][0]['id']
    setup = post('/api/workspace', op='export-session-setup', revision=state['revision'], id=session)['artifact']
    stored = command('upload', artifact=setup)
    runtime = command('create', setup=stored['object'][-4:])['runtime']
    if link:
        post('/api/workspace', op='record-session', revision=state['revision'], id=session, session=runtime['id'], game=runtime['game'], content=runtime['content'], root=runtime['root'])
    forest = 'Forest'.encode().hex()
    command('place', devices=f'020000000010.{forest}.2000.3000_020000000011.{forest}.7500.3500_020000000012.{forest}.4700.7200' + (f'_0200000000c1.{forest}.5000.2000' if name == 'linking' else ''))
    if name == 'linking':
        command('link', **{'class': 'courier'}, devices='020000000033')
        return
    command('start')

def card_leaves(): root.guests.pop(next(iter(root.guests), None), None)

def conflicts():
    """Hits and purchases that should not have counted, as late news has it."""
    def one(device, time_, event, bound, severity, merge=True, state='open', ago=60):
        return dict(device=0x020000000010 + device, time=time_, at=time.monotonic() - ago, **{'class': 0}, event=event, value=event - 1, test='atLeast', bound=bound, severity=severity, merge=merge, state=state)
    root.shared = [0, 7]
    root.conflicts = [one(0, 1000, 1, 1, 'high') | dict(fix='0:10'), one(3, 2000, 2, 10, 'low', False, ago=400), one(1, 3000, 2, 8, 'auto', ago=15), one(2, 4000, 1, 1, 'high', state='merged', ago=900), one(4, 5000, 2, 5, 'auto', state='unneeded', ago=4000)]

def break_device():
    root.devices[2]['broken'] = True
    root.devices[3]['values'] = '5/4,2'
    root.devices[4]['heard'] = 95000

def mend_device():
    for d in root.devices[1:]: d['broken'], d['values'] = False, ','.join(v.split('/')[0] for v in d['values'].split(','))
    if len(root.devices) > 4: root.devices[4]['heard'] = 500

def replug():
    path = root.plug()
    os.unlink(link)
    os.symlink(path, link)
    if not has_root:
        stop_service()
        start_service()

def fail_run(): root.hard_error, root.hard_error_sent = 'StorageFull', False  # A real root goes on saying running=1.
def helper_start(): root.running, root.seq = 1, root.seq + 1
def helper_pause(): root.running, root.seq = 0, root.seq + 1

controls = {
    'Unplug the root': root.unplug, 'Plug the root in': replug, 'A device cannot be followed': break_device, 'Everything is mended': mend_device,
    'A device joins': join, 'A player is switched off': switch_off, 'Everyone is switched on': switch_on, 'A player is swapped for another': swap,
    'Another device comes without a class': another_waits, 'A card leaves its reader': card_leaves, 'Events that should not have counted': conflicts, 'The whole session stops with an error': fail_run,
    'A helper starts the session': helper_start, 'A helper pauses it': helper_pause,
}

class Controls(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        buttons = ''.join(f'<p><button name=do value="{name}">{name}</button>' for name in controls)
        body = f'<!doctype html><meta name=viewport content="width=device-width"><title>Simulated root</title><h1>Simulated root</h1><p>{args.scenario}: {scenarios[args.scenario]}<form method=post>{buttons}</form>'.encode()
        self.send_response(200)
        self.send_header('Content-Type', 'text/html; charset=utf-8')
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        action = parse_qs(self.rfile.read(int(self.headers['Content-Length'])).decode()).get('do', [''])[0]
        if action in controls and (life or controls[action] not in (join, swap, switch_off, switch_on)): controls[action]()
        self.send_response(303)
        self.send_header('Location', '/')
        self.end_headers()

    def log_message(self, *_): pass

def interrupted(*_): raise KeyboardInterrupt
signal.signal(signal.SIGTERM, interrupted)

name = args.scenario
running = name in ('running', 'fifty', 'hundred', 'rows', 'device-error', 'session-error', 'other-session', 'linking')
with tempfile.TemporaryDirectory(dir=cache) as directory:
    workspace = directory + '/workspace'
    os.mkdir(workspace)
    link = directory + '/root'  # The root's terminal, by a name that stays the same when it is plugged in again.
    os.symlink(os.ttyname(root.slave), link)
    file = pathlib.Path(directory) / 'routing.tet'
    file.write_bytes(package(7))
    (pathlib.Path(directory) / 'names.txt').write_text(names(package(7)))
    if name == 'old-game': install(6)
    elif name not in ('empty', 'no-game'): install(7)
    populate(6 if name in ('device-error', 'session-error', 'other-session') else 0)
    if name == 'device': root.root = 0
    if name == 'linking': wait(0x31, 0x32, 0x33, 0x35, 0x36)
    if name in ('linking', 'running'):
        cards = [dict(id=0x0a0b0c0d0e0f + i, colour=c, marking=m, **{'class': k}) for i, (c, m, k) in enumerate([(2, 17, 'parcel'), (None, None, None)])]
        root.guests = {0x020000000010 + i: card for i, card in enumerate(cards)}
        for card in cards: card['at'] = time.monotonic()
    if name == 'running': wait(0x31)
    crowd = {'linking': (4, 4), 'running': (12, 14), 'rows': (6, 6), 'fifty': (50, 52), 'hundred': (100, 100)}.get(name, (0, 9))
    life = None if len(root.devices) > 1 else Life(*crowd)
    if life: life.start()
    try:
        start_service(name != 'no-root')
        if name not in ('empty', 'device'): seed()
        if running:
            run_it(link=name != 'other-session')
            time.sleep(1)  # Its devices have joined before anyone looks.
        if name == 'device-error': break_device()
        if name == 'session-error': fail_run()
        if name == 'unplug': root.unplug_at = 'data'
        if name == 'lost-create': root.unplug_at = 'create'
        if name == 'refused': root.reject, root.reject_reason = 'create', 'invalid setup: device 020000000010: class player requires setup key team'
        print(f'{name}: {scenarios[name]}\nPage      http://{address}:{args.port}/?mode=service\nControls  http://{address}:{args.port + 1}/\nGame file {file}\nNames     {file.with_name("names.txt")}', flush=True)
        http.server.HTTPServer((address, args.port + 1), Controls).serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        for stop in (signal.SIGINT, signal.SIGTERM): signal.signal(stop, signal.SIG_IGN)
        if process: stop_service()
        root.stop = True
        root.thread.join(timeout=2)
