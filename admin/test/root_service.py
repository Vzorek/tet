"""Exercise the real HTTP/serial proxy against a noisy PTY root; no hardware."""
import contextlib
import hashlib
import http.client
import json
import os
import pathlib
import socket
import subprocess
import sys
import tempfile
import time
from urllib.parse import urlencode

executable, web = sys.argv[1:3]

from simulated_root import Root

@contextlib.contextmanager
def service(connected=True):
    with socket.socket() as sock:
        sock.bind(('127.0.0.1', 0))
        port = sock.getsockname()[1]
    root = Root()
    with tempfile.TemporaryDirectory() as directory:
        # The service opens the root by one path, as a udev name is: it leads to the new terminal after `plug`.
        root.path = directory + '-root'
        os.symlink(os.ttyname(root.slave), root.path)
        process = subprocess.Popen([executable, directory, web, str(port)] + ([root.path] if connected else []), stdout=subprocess.DEVNULL)
        def request(fields, path='/api/root', origin=None, host=None):
            headers = {'Content-Type':'application/x-www-form-urlencoded', 'X-Bricks-Admin':'1'}
            if origin:
                headers['Origin'] = origin
            if host:
                headers['Host'] = host
            connection = http.client.HTTPConnection('127.0.0.1', port, timeout=10)
            connection.request('POST', path, urlencode(fields), headers)
            response = connection.getresponse()
            result = response.status, json.loads(response.read())
            connection.close()
            return result
        try:
            for _ in range(100):
                try:
                    with socket.create_connection(('127.0.0.1', port), timeout=.1):
                        break
                except OSError:
                    time.sleep(.02)
            else:
                raise AssertionError('Service failed to start')
            yield root, request, port
        finally:
            process.terminate()
            process.wait(timeout=5)
            root.stop = True
            root.thread.join(timeout=2)
            os.unlink(root.path)
            root.unplug()

def observation(request):
    code, body = request({'op':'status'})
    assert code == 200, body
    return {k:v for k,v in body['observed'].items() if k in ('mac', 'session', 'running')}

def artifact(request):
    code, body = request(dict(op='save-setup',revision=0,id='',name='Test',game='test',assignments='020000000001 ' + ' '.join(f'key{i}={i}' for i in range(64))), '/api/workspace')
    assert code == 200, body
    code, body = request(dict(op='export-setup',revision=1,id=body['state']['setups'][0]['id']), '/api/workspace')
    assert code == 200, body
    return body['artifact']

with service() as (root, request, port):
    current = observation(request)
    before = len(root.commands)
    assert request({'op':'start', **current}, origin='http://evil.example')[0] == 403
    assert request({'op':'wipe', **current})[0] == 400
    assert request({'op':'start', **current, 'mac':'020000000001\nstart'})[0] == 400
    assert request({'op':'upload', **current, 'artifact':'ffff'})[0] == 400
    assert request([('op','status'), ('op','start')])[0] == 400
    assert len(root.commands) == before
    # The Host names this service at an address or a name of this computer (bricks::admin::trusted), at its port.
    assert request({'op':'status'}, host=f'localhost:{port}', origin=f'http://localhost:{port}')[0] == 200
    assert request({'op':'status'}, host=f'{socket.gethostname()}:{port}')[0] == 200
    assert request({'op':'status'}, host=f'{socket.gethostname()}.local:{port}')[0] == 200
    assert request({'op':'status'}, host=f'evil.example:{port}')[0] == 403
    assert request({'op':'status'}, host=f'127.0.0.1:{port + 1}')[0] == 403
    assert request({'op':'status'}, host=f'localhost:{port}', origin=f'http://127.0.0.1:{port}')[0] == 403
    stale = dict(current, session='00000123')
    assert request({'op':'start', **stale})[0] == 409
    assert root.commands[-1] == 'status'
    # The guard has no counter: `seq`, which devices that join move, is not a field of a command.
    assert request({'op':'start', **current, 'seq':'0'})[0] == 400
    assert (body := request({'op':'status'})[1]['observed'])['loaded'] is False and body['started'] is False, body
    data = artifact(request)
    code, uploaded = request({'op':'upload', **current, 'artifact':data})
    assert code == 200, uploaded
    assert uploaded['object'] == '5345545500000001'  # Setup 1.
    code, created = request({'op':'create', **current, 'setup':uploaded['object'][-4:]})
    assert code == 200 and created['observed']['running'] == '0', created
    current = observation(request)
    assert request({'op':'status'})[1]['observed']['loaded'] is True
    assert request({'op':'start', **current})[0] == 200
    assert request({'op':'pause', **current})[0] == 409  # stale run observation
    current = observation(request)
    assert request({'op':'status'})[1]['observed']['started'] is True
    root.seq += 5  # Devices joined since the page looked: Pause still goes through.
    assert request({'op':'create', **current, 'setup':uploaded['object'][-4:]})[0] == 409
    assert request({'op':'pause', **current})[0] == 200
    root.fail = 'create'
    code, body = request({'op':'create', **observation(request), 'setup':uploaded['object'][-4:]})
    assert code == 503 and body['uncertain'], body
    before = len(root.commands)
    # Until the root has been looked at again, nothing more is sent to it.
    assert request({'op':'pause', **current})[0] == 503
    assert request({'op':'live', 'since':'0'})[0] == 503
    assert len(root.commands) == before
    # Looking passes over what still comes for the lost command, even a false status; the first sync goes unanswered.
    os.write(root.fd, b'TET OK create deadbeef\n')
    root.late = ['TET OK create deadbeef', 'TET STATUS mac=020000000001 root=1 seq=99 session=000000ee setup=0001 game=00000000000000ee running=1 started=1 error=none']
    root.lose_syncs = 1
    code, body = request({'op':'status'})
    assert code == 200 and body['observed']['running'] == '0' and body['observed']['seq'] != '99', body
    assert [c[:4] for c in root.commands[before:]] == ['sync', 'sync', 'stat'] and root.commands[before] != root.commands[before + 1]
    assert sum(c.startswith('create ') for c in root.commands) == 2  # no retry
    root.fail = None
    assert request({'op':'create', **observation(request), 'setup':uploaded['object'][-4:]})[0] == 200

with service() as (root, request, port):
    # Unplugged, then plugged in again as a new terminal: connecting is enough.
    assert request({'op':'status'})[0] == 200
    root.unplug()
    os.unlink(root.path)
    assert request({'op':'status'})[0] == 503
    os.symlink(root.plug(), root.path)
    assert request({'op':'status'})[0] == 200
    # The same, without the admin having noticed.
    root.unplug()
    os.unlink(root.path)
    os.symlink(root.plug(), root.path)
    assert request({'op':'status'})[0] == 200

with service() as (root, request, port):
    # Connections that send nothing, and one that trickles, hold up no one for long.
    idle = [socket.create_connection(('127.0.0.1', port)) for _ in range(6)]
    began = time.monotonic()
    assert request({'op':'status'})[0] == 200
    assert time.monotonic() - began < 1
    idle[-1].sendall(b'GET / HTTP/1.1\r\n')
    time.sleep(.5)
    began = time.monotonic()
    assert request({'op':'status'})[0] == 200
    assert time.monotonic() - began < 6
    for connection in idle: connection.close()

with service() as (root, request, port):
    # A run that a hard error stopped still counts as running on the root; only a new run ends it.
    uploaded = request({'op':'upload', **observation(request), 'artifact':artifact(request)})[1]['object']
    assert request({'op':'create', **observation(request), 'setup':uploaded[-4:]})[0] == 200
    assert request({'op':'start', **observation(request)})[0] == 200
    root.hard_error = 'StorageFull'
    assert request({'op':'create', **observation(request), 'setup':uploaded[-4:]})[0] == 200
    code, body = request({'op':'status'})
    assert body['observed']['running'] == '0' and body['observed']['error'] == 'none', body

with service() as (root, request, port):
    data = artifact(request)
    root.staging = b'left over from previous writer'
    assert request({'op':'upload', **observation(request), 'artifact':data})[0] == 200

with service() as (root, request, port):
    # The game's params, during the run too: their values and limits, and only a name and a number reach the console.
    assert request({'op':'params'})[0] == 409  # No session.
    setup = request({'op':'upload', **observation(request), 'artifact':artifact(request)})[1]['object']
    request({'op':'create', **observation(request), 'setup':setup[-4:]})
    def ask(op, **fields): return request({'op':op, **observation(request), **fields})
    assert request({'op':'params'})[1]['params'] == []
    root.params = [['hit', 100, 1, 1000], ['altar.rest', 4294967295, 0, 4294967295]]
    assert ask('start')[0] == 200
    assert request({'op':'params'})[1]['params'] == [dict(name='hit', value=100, min=1, max=1000), dict(name='altar.rest', value=4294967295, min=0, max=4294967295)]
    code, body = ask('param', name='hit', value='250')
    assert code == 200 and body['observed']['running'] == '1' and root.params[0][1] == 250, body
    assert ask('param', name='altar.rest', value='0')[0] == 200 and root.params[1][1] == 0
    code, body = ask('param', name='hit', value='1001')
    assert code == 409 and body == {'error': 'TET ERROR param: hit is from 1 through 1000', 'uncertain': False}, body
    assert ask('param', name='heal', value='1')[0] == 409
    assert request({'op':'param', **dict(observation(request), mac='020000000099'), 'name':'hit', 'value':'1'})[0] == 409
    identity, before = observation(request), len(root.commands)
    for fields in (dict(name='hit'), dict(name='', value='1'), dict(name='hit 5\nstart', value='1'), dict(name='hit', value='-1'), dict(name='hit', value='4294967296'),
                   dict(name='hit', value='1 2'), dict(name='hit', value=''), dict(name='hit', value='0x10'), dict(name='hit', value='1', devices='a')):
        assert request({'op':'param', **identity, **fields})[0] == 400, fields
    assert request({'op':'params', 'name':'hit'})[0] == 400 and len(root.commands) == before
    assert root.params[0][1] == 250
    # A lost answer is not sent again.
    root.fail = 'param'
    code, body = request({'op':'param', **identity, 'name':'hit', 'value':'7'})
    assert code == 503 and body['uncertain'] and root.commands.count('param hit 7') == 1, body
    root.fail = None
    # One from before there were any.
    root.old_console = True
    assert request({'op':'status'})[0] == 200
    code, body = request({'op':'params'})
    assert code == 409 and not body['uncertain'], body

def conflict(**fields): return dict(device=0x020000000004, time=183250, at=time.monotonic(), **{'class': 2}, event=3, value=0, test='atLeast', bound=1, severity='high', merge=True, state='open') | fields

with service() as (root, request, port):
    # The game's shared values, and the events whose condition did not hold after all.
    assert request({'op':'shared'})[0] == 409  # No session.
    setup = request({'op':'upload', **observation(request), 'artifact':artifact(request)})[1]['object']
    request({'op':'create', **observation(request), 'setup':setup[-4:]})
    def ask(op, **fields): return request({'op':op, **observation(request), **fields})
    def shared(): return request({'op':'shared'})[1]['shared']
    assert shared() == dict(change='0' * 16, values=[], conflicts=[])
    root.shared, root.changes = [0, -5], 9
    assert shared() == dict(change=f'{9:016x}', values=[0, -5], conflicts=[])
    root.conflicts = [conflict(fix='0:10,1:-7'), conflict(device=0x020000000001, time=5, severity='low', merge=False, test='atMost', bound=-7, value=1), conflict(time=9, severity='auto', state='unneeded', fix='same')]
    first, second, third = shared()['conflicts']
    assert 0 <= first.pop('ago') < 60000
    assert first == dict(device='020000000004', time=183250, **{'class': 2}, event=3, value=0, test='atLeast', bound=1, severity='high', merge=True, state='open', fix=[[0, 10], [1, -7]])
    assert (second['fix'], third['fix']) == (None, [])
    assert (second['device'], second['test'], second['bound'], second['merge'], third['state']) == ('020000000001', 'atMost', -7, False, 'unneeded')
    # Decided: only such a decision, device and time reach the console.
    assert ask('conflict', answer='apply', device='020000000004', time='183250')[0] == 200 and root.conflicts[0]['state'] == 'merged'
    code, body = ask('conflict', answer='apply', device='020000000001', time='5')
    assert code == 409 and not body['uncertain'] and 'no such conflict' in body['error'], body
    assert ask('conflict', answer='dismiss', device='020000000001', time='5')[0] == 200 and len(root.conflicts) == 2
    # Set or added to, as far as nobody else did meanwhile; what that breaks is said.
    code, body = ask('share', change='set', value='0', amount='40', after=f'{9:x}'.zfill(16))
    assert code == 200 and root.shared == [40, -5] and 'warnings' not in body, body
    code, body = ask('share', change='add', value='0', amount='-41', after=f'{9:x}'.zfill(16))
    assert code == 409 and 'another change since' in body['error'] and root.shared[0] == 40, body
    code, body = ask('share', change='add', value='0', amount='-41', after=f'{10:x}'.zfill(16))
    assert code == 200 and root.shared[0] == -1 and body['warnings'] == ['invariant "alive" does not hold'], body
    assert request({'op':'share', **dict(observation(request), mac='020000000099'), 'change':'set', 'value':'0', 'amount':'1', 'after':f'{11:x}'.zfill(16)})[0] == 409
    identity, before = observation(request), len(root.commands)
    good = {'conflict': dict(answer='apply', device='020000000004', time='9'), 'share': dict(change='set', value='0', amount='1', after='0' * 16)}
    for op, wrong in (('conflict', dict(answer='drop')), ('conflict', dict(device='4')), ('conflict', dict(device='02000000000g')), ('conflict', dict(time='-1')), ('conflict', dict(time='9 start')), ('conflict', dict(more='1')),
                      ('share', dict(change='after')), ('share', dict(value='256')), ('share', dict(amount='--1')), ('share', dict(amount='2147483648')), ('share', dict(amount='1 add 0 5')), ('share', dict(after='9'))):
        assert request({'op':op, **identity, **good[op], **wrong})[0] == 400, (op, wrong)
    assert request({'op':'shared', 'since':'1'})[0] == 400 and len(root.commands) == before
    # A line that other output spoiled refuses the reading and blocks nothing; a lost answer is not sent again.
    for bad in (dict(severity='odd'), dict(bound='x'), dict(state='open TET'), dict(severity='open'), dict(fix='0'), dict(fix='0:x'), dict(fix='x:1')):
        root.conflicts = [conflict(**bad)]
        code, body = request({'op':'shared'})
        assert code == 409 and not body['uncertain'], (bad, body)
    # Firmware from before a conflict told of its fix.
    root.conflicts = [conflict(fix='')]
    assert [c['fix'] for c in shared()['conflicts']] == [None]
    root.conflicts = []
    root.fail = 'share'
    code, body = request({'op':'share', **identity, **good['share']})
    assert code == 503 and body['uncertain'] and sum(c.startswith('share after') for c in root.commands) == 4, body
    root.fail, root.old_console = None, True
    assert request({'op':'status'})[0] == 200
    code, body = request({'op':'shared'})
    assert code == 409 and not body['uncertain'], body

with service() as (root, request, port):
    # Provisioning: from a pause, values of a device or a card by field code, and back to the pause.
    setup = request({'op':'upload', **observation(request), 'artifact':artifact(request)})[1]['object']
    request({'op':'create', **observation(request), 'setup':setup[-4:]})
    def ask(op, **fields): return request({'op':op, **observation(request), **fields})
    code, body = ask('correct', device='020000000004', values='3-1')
    assert code == 409 and 'only in provisioning' in body['error'], body
    code, body = ask('provision', on='1')
    assert code == 200 and body['observed']['provisioning'] == '1', body
    code, body = ask('start')
    assert code == 409 and 'leave provisioning' in body['error'], body
    code, body = ask('correct', device='020000000004', values='3-1_7.2-40')
    assert code == 200 and root.corrected == [['020000000004', '3', '1', '7:2', '40']], body
    for wrong in (dict(values=''), dict(values='3'), dict(values='x-1'), dict(values='3--1'), dict(device='4'), dict(values='_'.join(['1-1'] * 17))):
        assert request({'op':'correct', **observation(request), 'device':'020000000004', 'values':'1-1', **wrong})[0] == 400, wrong
    assert ask('provision', on='2')[0] == 400
    code, body = ask('provision', on='0')
    assert code == 200 and body['observed']['provisioning'] == '0' and body['observed']['running'] == '0', body

with service() as (root, request, port):
    # The game's schedule (docs/sessions.md#the-games-schedule): its steps and the timeline read with the session's clock, a start or a
    # pause scheduled in seconds from now, and the next step, a skip and a cancel by number.
    assert request({'op':'schedule'})[0] == 409  # No session.
    root.plan = [dict(action='pause', clock='game', s=600, prepared=True), dict(action='start', clock='after', s=60, prepared=False), dict(action='send', clock='sinceStart', s=3600, prepared=False)]
    setup = request({'op':'upload', **observation(request), 'artifact':artifact(request)})[1]['object']
    request({'op':'create', **observation(request), 'setup':setup[-4:]})
    def ask(op, **fields): return request({'op':op, **observation(request), **fields})
    def schedule():
        code, body = request({'op':'schedule'})
        assert code == 200, body
        return body['schedule']
    read = schedule()
    assert [(s['step'], s['action'], s['clock'], s['seconds'], s['prepared'], s['state'], s['at']) for s in read['steps']] == [(0, 'pause', 'game', 600, True, 'waiting', None), (1, 'start', 'after', 60, False, 'waiting', None), (2, 'send', 'sinceStart', 3600, False, 'waiting', None)], read
    assert read['entries'] == [] and read['size'] == 0 and 0 <= read['time'] < 60000, read
    assert ask('start')[0] == 200
    read = schedule()
    first = read['steps'][0]
    assert first['state'] == 'prepared' and 595000 < first['at'] - read['time'] <= 600000, read
    assert [(e['entry'], e['kind'], e['step'], e['cancelled']) for e in read['entries']] == [(0, 'start', None, False), (1, 'pause', 0, False)], read
    code, body = ask('pause', **{'in':'90'})
    assert code == 200 and body['object'] == '2' and body['observed']['running'] == '1' and root.commands[-2] == 'pause +90', body
    assert ask('cancel', entry='2')[0] == 200 and 'cancel 2' in root.commands
    code, body = ask('cancel', entry='2')
    assert code == 409 and not body['uncertain'], body
    code, body = ask('next')
    assert code == 200 and body['object'] == '0' and body['observed']['running'] == '0', body
    assert ask('skip', step='1')[0] == 200 and 'skip 1' in root.commands
    read = schedule()
    assert [s['state'] for s in read['steps']] == ['done', 'done', 'waiting'], read
    assert [(e['kind'], e.get('target'), e['cancelled']) for e in read['entries']] == [('start', None, False), ('pause', None, True), ('pause', None, True), ('cancel', 2, False), ('cancel', 1, False), ('pause', None, False), ('done', 0, False), ('done', 1, False)], read
    code, body = ask('start', **{'in':'60'})
    assert code == 200 and body['object'] == '8' and body['observed']['running'] == '0' and 'start +60' in root.commands, body
    identity, before = observation(request), len(root.commands)
    for op, wrong in (('start', {'in':'0'}), ('start', {'in':'86401'}), ('pause', {'in':'-5'}), ('pause', {'in':'1 start'}), ('skip', {'step':'x'}), ('skip', {}), ('cancel', {'entry':'123456'}), ('next', {'step':'1'})):
        assert request({'op':op, **identity, **wrong})[0] == 400, (op, wrong)
    assert request({'op':'schedule', 'since':'1'})[0] == 400 and len(root.commands) == before
    # A root from before the schedule refuses the reading, and blocks nothing.
    root.reject, root.reject_reason = 'schedule', 'unknown command'
    code, body = request({'op':'schedule'})
    assert code == 409 and not body['uncertain'], body
    root.reject = None

with service() as (root, request, port):
    # Classes linked by hand, and what the setup on the root says of the devices.
    root.classes, root.types = ['root', 'router', 'truck'], {'semaphore': ['router', 'truck'], 'reader': ['truck'], 'logic-v2.0': ['router']}
    data = artifact(request)
    setup = request({'op':'upload', **observation(request), 'artifact':data})[1]['object']
    assert request({'op':'devices'})[0] == 409  # No session.
    first = request({'op':'create', **observation(request), 'setup':setup[-4:]})[1]['runtime']
    assert first['content'] == data
    a, b = '0200000000a1', '0200000000b2'
    for mac, kind in ((a, 'semaphore'), (b, 'reader')): root.waiting[int(mac, 16)] = dict(type=kind, name='box-3', at=time.monotonic())
    def ask(op, **fields): return request({'op':op, **observation(request), **fields})
    def listed():
        code, body = request({'op':'devices'})
        assert code == 200, body
        return {d['id']: d for d in body['devices']['list']}, body['devices']
    devices, body = listed()
    assert (devices[a]['state'], devices[a]['class'], devices[a]['name'], body['setup'], body['started']) == ('waiting', '', 'box-3', setup[-4:], False), body
    assert body['classes'] == {'semaphore': ['router', 'truck'], 'reader': ['truck']}
    # A type with its version in its name has its classes too; one that is no word is not asked about.
    for mac, kind in (('0200000000c3', 'logic-v2.0'), ('0200000000d4', 'a;b')): root.waiting[int(mac, 16)] = dict(type=kind, name='box-4', at=time.monotonic())
    assert listed()[1]['classes'] == {'semaphore': ['router', 'truck'], 'reader': ['truck'], 'logic-v2.0': ['router']}
    assert not any('a;b' in command for command in root.commands)
    for mac in ('0200000000c3', '0200000000d4'): del root.waiting[int(mac, 16)]
    # Nothing but classes and addresses reaches the console.
    identity = observation(request)
    before = len(root.commands)
    for op, fields in (('link', dict(devices=a)), ('link', {'class':'a b', 'devices':a}), ('link', {'class':'truck\nstart', 'devices':a}), ('link', {'class':'', 'devices':a}),
                       ('link', {'class':'truck', 'devices':'a1'}), ('blink', dict(devices='-')), ('unlink', dict(devices='_'.join([a] * 65))), ('blink', {'class':'truck', 'devices':a}),
                       ('place', dict(devices=a)), ('place', dict(devices=a + '.-.1.1')), ('place', dict(devices=a + '.6d.10001.1')), ('place', dict(devices=f"{a}.{'6d' * 33}.1.1")),
                       ('nickname', dict(devices=a + '.6d.1.1')), ('nickname', dict(devices=a + '.zz'))):
        assert request({'op':op, **identity, **fields})[0] == 400, (op, fields)
    assert len(root.commands) == before
    # One refused links none; neither does one sent on an old status.
    assert ask('link', **{'class':'router', 'devices':f'{a}_{b}'}) [0] == 409
    assert request({'op':'link', **dict(observation(request), mac='020000000099'), 'class':'truck', 'devices':a})[0] == 409
    assert listed()[0][a]['state'] == 'waiting'
    # Those that wait are told, and the session stays; the places and the nickname stay with the links.
    assert 'runtime' not in ask('link', **{'class':'truck', 'devices':f'{a}_{b}'})[1]
    assert {d['state'] for d in listed()[0].values()} == {'linked'}
    assert ask('place', devices=f'{a}.{"Les".encode().hex()}.2500.10000_0200000000c3.6d.1.2')[0] == 200
    assert ask('nickname', devices=f'{a}.{"Bára".encode().hex()}')[0] == 200
    devices, body = listed()
    assert [devices[a][k] for k in ('class', 'map', 'x', 'y', 'nickname')] == ['truck', 'Les', 2500, 10000, 'Bára'], devices
    assert devices['0200000000c3']['state'] == 'known' and body['setup'] == setup[-4:]
    # Said again, nothing is stored; taken back, a device that nothing more is said of goes.
    count = root.commands.count('put')
    assert ask('place', devices='0200000000c3.6d.1.2')[0] == 200 and root.commands.count('put') == count
    assert ask('place', devices='0200000000c3.-')[0] == 200 and '0200000000c3' not in listed()[0]
    assert ask('blink', devices=a)[0] == 200 and root.blinked == [int(a, 16)]
    # Once it has joined, another class keeps the session: the device starts its new class over. Also after the start.
    root.joining = {int(a, 16): 0}
    assert listed()[0][a]['state'] == 'joined'
    code, moved = ask('link', **{'class':'router', 'devices':a})
    assert code == 200 and 'runtime' not in moved and moved['observed']['session'] == first['id'], moved
    assert listed()[0][a]['class'] == 'router' and listed()[0][a]['nickname'] == 'Bára'
    assert ask('start')[0] == 200
    code, moved = ask('link', **{'class':'truck', 'devices':a})
    assert code == 200 and moved['observed']['session'] == first['id'] and listed()[0][a]['class'] == 'truck', moved
    assert ask('unlink', devices=b)[0] == 200 and listed()[0][b]['class'] == ''
    assert ask('place', devices=f'{a}.-')[0] == 200
    # The organizer changes the setup under its number: the root goes by the new one, and keeps its notes of the devices.
    assert ask('pause')[0] == 200
    changed = request(dict(op='save-setup',revision=1,id='setup-1',name='Test',game='test',assignments='020000000001 key1=5'), '/api/workspace')[1]['state']
    other = request(dict(op='export-setup',revision=changed['revision'],id='setup-1'), '/api/workspace')[1]['artifact']
    assert ask('upload', artifact=other)[1]['object'] == setup and root.objects[int(setup, 16)].hex() == other
    assert ask('create', setup=setup[-4:])[0] == 200
    devices, body = listed()
    assert body['setup'] == '0001' and devices[a]['nickname'] == 'Bára'
    stranger = request(dict(op='save-setup',revision=2,id='',name='Test',game='tost',assignments=''), '/api/workspace')[1]['state']
    stranger = request(dict(op='export-setup',revision=stranger['revision'],id=stranger['setups'][1]['id']), '/api/workspace')[1]['artifact']
    assert ask('upload', artifact=stranger)[1]['object'] == '5345545500000002'
    # What is on a device's reader.
    root.guests[int(a, 16)] = {'id': 0x0a0b0c0d0e0f, 'class': 'truck', 'colour': 2, 'marking': 0x11, 'at': time.monotonic()}
    root.guests[int(b, 16)] = {'id': 0x0a0b0c0d0e10, 'at': time.monotonic()}
    devices, _ = listed()
    guest = devices[a]['guest']
    assert guest.pop('seen') < 5000 and guest == {'id': '0a0b0c0d0e0f', 'class': 'truck', 'colour': 2, 'marking': 17}, devices
    assert [devices[b]['guest'][k] for k in ('class', 'colour', 'marking')] == ['', None, None]
    # A device's own colour and marking, which identify it.
    root.markers[int(a, 16)] = (2, 0x11)
    devices, _ = listed()
    assert devices[a]['marker'] == {'colour': 2, 'marking': 17} and devices[b]['marker'] == {'colour': 0, 'marking': 0}, devices
    # Another setup has notes of its own.
    assert ask('create', setup='0002')[0] == 200
    devices, body = listed()
    assert body['setup'] == '0002' and devices[a]['nickname'] == '', devices
    # What a device says of itself is only text, and cannot put the console out of step.
    for name, code in (('"\\<b>', 200), ('two words', 409)):
        root.waiting[7] = dict(type=';start', name=name, at=time.monotonic())
        assert request({'op':'devices'})[0] == code
        assert request({'op':'status'})[0] == 200
    assert not any(';start' in c for c in root.commands)

with service() as (root, request, port):
    # A root from before linking: uploads and runs work, only linking does not.
    root.old_console = True
    uploaded = request({'op':'upload', **observation(request), 'artifact':artifact(request)})
    assert uploaded[0] == 200
    assert request({'op':'create', **observation(request), 'setup':uploaded[1]['object'][-4:]})[0] == 200
    code, body = request({'op':'devices'})
    assert code == 409 and not body['uncertain'], body

with service() as (root, request, port):
    # An unsolicited hard-error line is a diagnostic: the next exchange still gets its own reply.
    assert request({'op':'status'})[0] == 200
    root.hard_error, root.hard_error_sent = 'StorageFull', False
    code, body = request({'op':'status'})
    assert code == 200 and body['observed']['error'] == 'StorageFull', body
    assert root.hard_error_sent
    assert request({'op':'status'})[0] == 200

with service() as (root, request, port):
    root.oversized_log = True
    code, body = request({'op':'status'})
    assert code == 503 and body['uncertain']
    root.oversized_log = False
    assert request({'op':'status'})[0] == 200

for failure in ('reject', 'wrong_hash', 'wrong_state'):
    with service() as (root, request, port):
        data = artifact(request)
        if failure == 'wrong_hash':
            root.wrong_hash = True
            code, body = request({'op':'upload', **observation(request), 'artifact':data})
        else:
            code, uploaded = request({'op':'upload', **observation(request), 'artifact':data})
            assert code == 200
            if failure == 'reject':
                root.reject = 'create'
                code, body = request({'op':'create', **observation(request), 'setup':uploaded['object'][-4:]})
            else:
                assert request({'op':'create', **observation(request), 'setup':uploaded['object'][-4:]})[0] == 200
                root.wrong_state = True
                code, body = request({'op':'start', **observation(request)})
        if failure == 'reject':
            # The root refused: nothing is uncertain, and it can be asked again at once.
            assert code == 409 and not body['uncertain'] and 'missing game package' in body['error'], (code, body)
            root.reject = None
            assert request({'op':'create', **observation(request), 'setup':uploaded['object'][-4:]})[0] == 200
            continue

        assert code == 503 and body['uncertain'], (failure, code, body)
        before = len(root.commands)
        assert request({'op':'catalog'})[0] == 503
        assert len(root.commands) == before
        assert request({'op':'status'})[0] == 200

fixture = pathlib.Path(__file__).resolve().parents[2] / 'test/fixtures/package-golden.hex'
package = fixture.read_text().strip()
with service(connected=False) as (root, request, port):
    code, body = request({'op':'inspect-package', 'artifact':package})
    assert code == 200 and body['package']['name'] == 'golden', body
    assert request({'op':'status'})[0] == 503
    assert root.commands == []

with service() as (root, request, port):
    current = observation(request)
    before = len(root.commands)
    for bad in ('4703', 'ffff', package[:-2], package + '00'):
        assert request({'op':'inspect-package', 'artifact':bad})[0] == 400
        assert request({'op':'install-package', **current, 'artifact':bad})[0] == 400
    code, body = request({'op':'inspect-package', 'artifact':package})
    assert code == 200 and body['package']['revision'] == 7
    assert len(root.commands) == before
    code, body = request({'op':'install-package', **current, 'artifact':package})
    assert code == 200 and body['object'] == hashlib.sha256(bytes.fromhex(package)).hexdigest()[:16], body
    assert body['package']['id'] == body['object']
    code, catalog = request({'op':'catalog'})
    assert code == 200 and catalog['games'][0]['selected'] and catalog['games'][0]['id'] == body['object'], catalog
    root.running = 1
    before = len(root.commands)
    assert request({'op':'install-package', **observation(request), 'artifact':package})[0] == 409
    assert all(c == 'status' for c in root.commands[before:])
    root.running = 0
    # A root of another format version, or of older firmware that says none, would refuse the game: the page says why
    # and sends nothing. So does a game of another format version than the page's.
    for said, why in ((root.format + 1, f'this game needs Tet format {root.format}; the root has format {root.format + 1}: rebuild the game'),
                      (root.format - 1, f'the root has format {root.format - 1}: reflash the root'),
                      (None, 'the root has an older Tet without a format: reflash the root')):
        actual, root.format = root.format, said
        before = len(root.commands)
        code, body = request({'op':'install-package', **observation(request), 'artifact':package})
        assert code == 409 and why in body['error'], (code, body)
        assert all(c == 'status' for c in root.commands[before:])
        root.format = actual
    for version in (root.format - 1, root.format + 1):
        other = package[:2] + version.to_bytes(2, 'little').hex() + package[6:]
        code, body = request({'op':'inspect-package', 'artifact':other})
        assert code == 400 and f'this game needs Tet format {version}; this page has format {root.format}' in body['error'], body
    # Enlarge a structurally valid fixture's first logic range to the 64 KiB library limit.
    # Its stub code is not executed by inspection or this transport simulator.
    data = bytes.fromhex(package)
    offset = data.index(bytes.fromhex('0100000050'))
    extra = 65536 - len(data)
    data = data[:offset] + (extra + 1).to_bytes(4, 'little') + b' ' * extra + data[offset + 4:]
    assert len(data) == 65536
    code, body = request({'op':'install-package', **observation(request), 'artifact':data.hex()})
    assert code == 200 and body['object'] == hashlib.sha256(data).hexdigest()[:16], body
    before = len(root.commands)
    assert request({'op':'install-package', **current, 'artifact':data.hex() + '00'})[0] == 400
    assert request({'op':'inspect-package', 'artifact':'00' * 70000})[0] == 413
    assert request({'op':'list', 'padding':'x' * 74000}, '/api/workspace')[0] == 413
    assert len(root.commands) == before

with service() as (root, request, port):
    root.fail = 'put'
    code, body = request({'op':'install-package', **observation(request), 'artifact':package})
    assert code == 503 and body['uncertain']
    assert root.commands.count('put') == 1
    before = len(root.commands)
    assert request({'op':'inspect-package', 'artifact':package})[0] == 200
    assert request({'op':'catalog'})[0] == 503
    assert len(root.commands) == before

with service() as (root, request, port):
    data = artifact(request)
    code, uploaded = request({'op':'upload', **observation(request), 'artifact':data})
    assert code == 200
    root.reject = 'read'
    code, body = request({'op':'create', **observation(request), 'setup':uploaded['object'][-4:]})
    assert code == 409, body
    assert not any(c.startswith('create ') for c in root.commands), 'Old firmware must fail before creating a session'

with service() as (root, request, port):
    assert request({'op':'install-package', **observation(request), 'artifact':package})[0] == 200
    root.corrupt_read = True
    code, body = request({'op':'catalog'})
    assert code == 503 and 'hash mismatch' in body['error'], body

# What a bundle takes from the root (docs/setups.md#bundles): a game's package read back, and where the root's notes of any setup place
# devices, loaded or not, which `place` with `setup` writes.
with service() as (root, request, port):
    code, body = request({'op':'install-package', **observation(request), 'artifact':package})
    assert code == 200, body
    code, body = request({'op':'package', 'id':body['object']})
    assert code == 200 and body['artifact'] == package, body
    for bad in ({'id':'0' * 16}, {'id':'12'}, {'id':body['observed']['mac']}, {}):
        assert request({'op':'package', **bad})[0] == 400, bad
    code, uploaded = request({'op':'upload', **observation(request), 'artifact':artifact(request)})
    assert code == 200, uploaded
    code, body = request({'op':'package', 'id':uploaded['object']})
    assert code == 400 and 'not a game' in body['error'], body
    assert request({'op':'status'})[0] == 200
    assert root.session == 0
    code, body = request({'op':'places', 'setup':'0009'})
    assert code == 200 and body['places'] == [], body
    field, cellar = 'Playing field'.encode().hex(), 'Cellar'.encode().hex()
    code, body = request({'op':'place', **observation(request), 'setup':'0009', 'devices':f'020000000002.{field}.2500.10000_020000000001.{cellar}.0.1'})
    assert code == 200, body
    code, body = request({'op':'places', 'setup':'0009'})
    assert body['places'] == [{'id':'020000000001', 'map':'Cellar', 'x':0, 'y':1}, {'id':'020000000002', 'map':'Playing field', 'x':2500, 'y':10000}], body
    assert request({'op':'place', **observation(request), 'setup':'0009', 'devices':'020000000001.-'})[0] == 200
    assert request({'op':'places', 'setup':'0009'})[1]['places'] == [{'id':'020000000002', 'map':'Playing field', 'x':2500, 'y':10000}]
    assert request({'op':'places', 'setup':'000a'})[1]['places'] == []
    before = len(root.commands)
    for bad in ({'setup':'0000'}, {'setup':'9'}, {'setup':'zzzz'}, {}):
        assert request({'op':'places', **bad})[0] == 400, bad
    assert request({'op':'place', **observation(request), 'setup':'0000', 'devices':f'020000000001.{field}.0.0'})[0] == 400
    assert request({'op':'nickname', **observation(request), 'setup':'0009', 'devices':'020000000001.-'})[0] == 400
    assert all(c == 'status' for c in root.commands[before:])
    # Without `setup`, `place` still needs a loaded session, whose setup it writes.
    assert request({'op':'place', **observation(request), 'devices':f'020000000001.{field}.0.0'})[0] == 409

if '--browser' in sys.argv:
    with service() as (root, request, port):
        root.params = [['hit', 100, 1, 1000], ['team.rest', 5, 0, 60]]
        root.shared = [0]
        root.plan = [dict(action='pause', clock='game', s=600, prepared=True), dict(action='start', clock='after', s=60, prepared=False), dict(action='pause', clock='sinceStart', s=3600, prepared=True)]
        root.conflicts = [conflict(severity='low', merge=False, time=1), conflict(time=2), conflict(time=2), conflict(time=3, severity='auto', state='merged'), conflict(time=4, severity='auto'), conflict(time=4, severity='auto', event=4)]
        env = dict(os.environ, ADMIN_URL=f'http://127.0.0.1:{port}')
        subprocess.run(['node', str(pathlib.Path(__file__).with_name('root-browser.mjs'))], env=env, check=True)
        # Four runs per mode, three test runs that Build and run makes in the service's, and one for each opening of a bundle, there and
        # in a fresh workspace; one that could not be linked, or whose answer was lost, is never made again.
        # In each mode, the next step now, a start in a minute, a skip and a cancel.
        assert [sum(c == line for c in root.commands) for line in ('next', 'start +60', 'skip 1')] == [2, 2, 2], root.commands
        assert sum(c.startswith('cancel ') for c in root.commands) == 2, root.commands
        creates = sum(c.startswith('create ') for c in root.commands)
        assert creates == 13, creates
        assert [(c['time'], c['state']) for c in root.conflicts] == [(2, 'merged'), (2, 'merged'), (4, 'open'), (4, 'open')], root.conflicts
print('Root proxy: package inspection/install/limits, upload hash, noisy serial, controls, stale guards, lost/late replies, staging contamination and origin rejection passed')
