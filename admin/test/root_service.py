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
            os.unlink(root.path)
            root.unplug()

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
    # Until the root has been looked at again, nothing more is sent to it.
    assert request({'op':'pause', **current})[0] == 503
    assert request({'op':'live', 'since':'0'})[0] == 503
    assert len(root.commands) == before
    # Looking passes over what still comes for the lost command, even a false status; the first sync goes unanswered.
    os.write(root.fd, b'TET OK create deadbeef\n')
    root.late = ['TET OK create deadbeef', 'TET STATUS mac=020000000001 root=1 seq=99 session=00000000000000ee run=00000000000000ee running=1 error=none']
    root.lose_syncs = 1
    code, body = request({'op':'status'})
    assert code == 200 and body['observed']['running'] == '0' and body['observed']['seq'] != '99', body
    assert [c[:4] for c in root.commands[before:]] == ['sync', 'sync', 'stat'] and root.commands[before] != root.commands[before + 1]
    assert sum(c.startswith('create ') for c in root.commands) == 2  # no retry
    root.fail = None
    assert request({'op':'create', **observation(request), 'setup':uploaded['object']})[0] == 200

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
    assert request({'op':'create', **observation(request), 'setup':uploaded})[0] == 200
    assert request({'op':'start', **observation(request)})[0] == 200
    root.hard_error = 'StorageFull'
    assert request({'op':'create', **observation(request), 'setup':uploaded})[0] == 200
    code, body = request({'op':'status'})
    assert body['observed']['running'] == '0' and body['observed']['error'] == 'none', body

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
                code, body = request({'op':'create', **observation(request), 'setup':uploaded['object']})
            else:
                assert request({'op':'create', **observation(request), 'setup':uploaded['object']})[0] == 200
                root.wrong_state = True
                code, body = request({'op':'start', **observation(request)})
        if failure == 'reject':
            # The root refused: nothing is uncertain, and it can be asked again at once.
            assert code == 409 and not body['uncertain'] and 'missing game package' in body['error'], (code, body)
            root.reject = None
            assert request({'op':'create', **observation(request), 'setup':uploaded['object']})[0] == 200
            continue

        assert code == 503 and body['uncertain'], (failure, code, body)
        before = len(root.commands)
        assert request({'op':'catalog'})[0] == 503
        assert len(root.commands) == before
        assert request({'op':'status'})[0] == 200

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
    assert request({'op':'catalog'})[0] == 503
    assert len(root.commands) == before

with service() as (root, request, port):
    data = artifact(request)
    code, uploaded = request({'op':'upload', **observation(request), 'artifact':data})
    assert code == 200
    root.reject = 'read'
    code, body = request({'op':'create', **observation(request), 'setup':uploaded['object']})
    assert code == 409, body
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
        assert sum(c.startswith('create ') for c in root.commands) == 4  # Two runs per mode; one that could not be linked is never made again.
print('Root proxy: package inspection/install/limits, upload hash, noisy serial, controls, stale guards, lost/late replies, staging contamination and origin rejection passed')
