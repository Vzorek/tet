"""Real loopback service: restart persistence (card rows included), conflict and origin rejection."""
import http.client
import pathlib
import socket
import subprocess
import sys
import tempfile
import time
import json
from urllib.parse import urlencode

executable, web = sys.argv[1:]
with socket.socket() as sock:
    sock.bind(('127.0.0.1', 0))
    port = sock.getsockname()[1]

def request(method, body='', headers=None):
    connection = http.client.HTTPConnection('127.0.0.1', port, timeout=4)
    connection.request(method, '/api/workspace', body, headers or {})
    response = connection.getresponse()
    result = (response.status, json.loads(response.read()))
    connection.close()
    return result

with tempfile.TemporaryDirectory() as directory:
    for iteration in range(2):
        process = subprocess.Popen([executable, directory, web, str(port)], stdout=subprocess.DEVNULL)
        try:
            for _ in range(50):
                try:
                    status, result = request('GET')
                    break
                except (ConnectionError, OSError):
                    time.sleep(.05)
            else:
                raise AssertionError('Service did not start')
            assert status == 200 and result['state']['revision'] == iteration
            if iteration == 0:
                command = urlencode(dict(op='save-setup', revision=0, id='', name='Restart', game='game', assignments='020000000001', cards='colour=2 truck load=1'))
                headers = {'Content-Type': 'application/x-www-form-urlencoded', 'X-Bricks-Admin': '1'}
                assert request('POST', command, {**headers, 'Origin':'http://evil.example'})[0] == 403
                assert request('POST', command, headers)[0] == 200
                assert request('POST', command, headers)[0] == 409
            else:
                assert result['state']['setups'][0]['name'] == 'Restart'
                assert result['state']['setups'][0]['cards'] == 'colour=2 truck load=1'
        finally:
            process.terminate()
            process.wait(timeout=5)
print('Service restart persistence, revision conflict and foreign-origin rejection passed')
