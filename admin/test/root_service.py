"""Exercise the real HTTP/serial proxy against a noisy PTY root; no hardware."""
import contextlib
import hashlib
import http.client
import json
import os
import pathlib
import pty
import select
import socket
import subprocess
import sys
import tempfile
import threading
import struct
import time
from urllib.parse import urlencode

executable, web = sys.argv[1:3]

class Root:
    def __init__(self, fd):
        self.fd = fd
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
        self.thread = threading.Thread(target=self.loop)
        self.thread.start()

    def loop(self):
        pending = b''
        while not self.stop:
            if not select.select([self.fd], [], [], .05)[0]:
                continue
            try:
                pending += os.read(self.fd, 4096)
            except OSError:
                continue
            while b'\n' in pending:
                line, pending = pending.split(b'\n', 1)
                line = line.decode().strip()
                self.commands.append(line)
                op = line.split(' ')[0]
                if self.hard_error and not self.hard_error_sent:
                    # A hard error starts between two requests: the root prints it unsolicited.
                    os.write(self.fd, f'TET ERROR {self.hard_error}\r\n'.encode())
                    self.hard_error_sent = True
                if self.oversized_log:
                    os.write(self.fd, b'L' * 9000 + b'\n')
                    continue
                if self.fail == op:
                    continue  # Simulate lost acknowledgment, including a late reply in tests.
                if self.reject == op:
                    os.write(self.fd, f'TET ERROR {op}: missing game package\n'.encode())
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
                        self.running = 0
                        value = self.session
                    elif op in ('start', 'pause'):
                        self.running = 0 if self.wrong_state else int(op == 'start')
                        self.seq += 1
                    else:
                        raise AssertionError(line)
                    reply = f'TET OK {op} {value:x}'
                # Fragment the reply and interleave ordinary ESP diagnostic lines.
                data = ('I (234) esp: ordinary log\r\n' + reply + '\r\n').encode()
                for part in (data[:17], data[17:]):
                    os.write(self.fd, part)

@contextlib.contextmanager
def service(connected=True):
    with socket.socket() as sock:
        sock.bind(('127.0.0.1', 0))
        port = sock.getsockname()[1]
    master, slave = pty.openpty()
    root = Root(master)
    with tempfile.TemporaryDirectory() as directory:
        process = subprocess.Popen([executable, directory, web, str(port)] + ([os.ttyname(slave)] if connected else []), stdout=subprocess.DEVNULL)
        def request(fields, path='/api/root', origin=None):
            headers = {'Content-Type':'application/x-www-form-urlencoded', 'X-Bricks-Admin':'1'}
            if origin:
                headers['Origin'] = origin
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
            os.close(slave)
            os.close(master)

def observation(request):
    code, body = request({'op':'status'})
    assert code == 200, body
    return {k:v for k,v in body['observed'].items() if k != 'error'}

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
    stale = dict(current, seq='123')
    assert request({'op':'start', **stale})[0] == 409
    assert root.commands[-1] == 'status'
    data = artifact(request)
    code, uploaded = request({'op':'upload', **current, 'artifact':data})
    assert code == 200, uploaded
    assert uploaded['object'] == hashlib.sha256(bytes.fromhex(data)).hexdigest()[:16]
    code, created = request({'op':'create', **current, 'setup':uploaded['object']})
    assert code == 200 and created['observed']['running'] == '0', created
    current = observation(request)
    assert request({'op':'start', **current})[0] == 200
    assert request({'op':'pause', **current})[0] == 409  # stale run observation
    current = observation(request)
    assert request({'op':'create', **current, 'setup':uploaded['object']})[0] == 409
    assert request({'op':'pause', **current})[0] == 200
    root.fail = 'create'
    code, body = request({'op':'create', **observation(request), 'setup':uploaded['object']})
    assert code == 503 and body['uncertain'], body
    before = len(root.commands)
    os.write(root.fd, b'TET OK create deadbeef\n')  # late reply must not acknowledge a new request
    assert request({'op':'status'})[0] == 503
    assert len(root.commands) == before
    assert sum(c.startswith('create ') for c in root.commands) == 2  # no retry

with service() as (root, request, port):
    data = artifact(request)
    root.staging = b'left over from previous writer'
    code, body = request({'op':'upload', **observation(request), 'artifact':data})
    assert code == 503 and body['uncertain']
    assert 'put' not in root.commands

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
    assert 'line too long' in body['error']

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
                code, body = request({'op':'create', **observation(request), 'setup':uploaded['object']})
            else:
                assert request({'op':'create', **observation(request), 'setup':uploaded['object']})[0] == 200
                root.wrong_state = True
                code, body = request({'op':'start', **observation(request)})
        assert code == 503 and body['uncertain'], (failure, code, body)
        before = len(root.commands)
        assert request({'op':'status'})[0] == 503
        assert len(root.commands) == before

fixture = pathlib.Path(__file__).resolve().parents[2] / 'tet/test/fixtures/package-golden.hex'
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
    assert request({'op':'status'})[0] == 503
    assert len(root.commands) == before

with service() as (root, request, port):
    data = artifact(request)
    code, uploaded = request({'op':'upload', **observation(request), 'artifact':data})
    assert code == 200
    root.reject = 'read'
    code, body = request({'op':'create', **observation(request), 'setup':uploaded['object']})
    assert code == 503 and body['uncertain']
    assert not any(c.startswith('create ') for c in root.commands), 'Old firmware must fail before creating a session'

with service() as (root, request, port):
    assert request({'op':'install-package', **observation(request), 'artifact':package})[0] == 200
    root.corrupt_read = True
    code, body = request({'op':'catalog'})
    assert code == 503 and 'hash mismatch' in body['error'], body

if '--browser' in sys.argv:
    with service() as (root, request, port):
        env = dict(os.environ, ADMIN_URL=f'http://127.0.0.1:{port}')
        subprocess.run(['node', str(pathlib.Path(__file__).with_name('root-browser.mjs'))], env=env, check=True)
        assert sum(c.startswith('create ') for c in root.commands) == 4  # workspace recovery never recreates a run
print('Root proxy: package inspection/install/limits, upload hash, noisy serial, controls, stale guards, lost/late replies, staging contamination and origin rejection passed')
