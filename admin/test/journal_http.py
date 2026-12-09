"""Exercise the shared ESP-style authenticated HTTP/stdio journal path on the host."""
import http.client
import json
import pathlib
import socket
import subprocess
import sys
import tempfile
import time
exe, web = sys.argv[1:]
with socket.socket() as sock:
    sock.bind(('127.0.0.1', 0))
    port = sock.getsockname()[1]

def request(path, auth=True, body=None):
    connection = http.client.HTTPConnection('127.0.0.1', port, timeout=4)
    headers = {'Authorization':'Basic YWRtaW46dGVzdC1wYXNzd29yZA=='} if auth else {}
    if body is not None:
        headers.update({'Content-Type':'application/x-www-form-urlencoded','X-Bricks-Admin':'1'})
    connection.request('POST' if body is not None else 'GET', path, body, headers)
    response = connection.getresponse()
    result = response.status, dict(response.getheaders()), response.read()
    connection.close()
    return result

with tempfile.TemporaryDirectory() as directory:
    for iteration in range(2):
        process = subprocess.Popen([exe, directory, web, str(port)])
        try:
            for _ in range(100):
                try:
                    with socket.create_connection(('127.0.0.1', port), timeout=.1): break
                except OSError: time.sleep(.02)
            status, headers, _ = request('/', auth=False)
            assert status == 401 and 'WWW-Authenticate' in headers
            assert request('/api/workspace', auth=False, body='op=list')[0] == 401
            assert request('/')[0] == 200
            status, _, body = request('/api/workspace', body='op=list')
            assert status == 200 and json.loads(body)['state']['revision'] == iteration
            if iteration == 0:
                assert request('/api/workspace', body='op=save-setup&revision=0&id=&name=SD&game=demo&assignments=020000000001')[0] == 200
            else:
                assert json.loads(body)['state']['setups'][0]['name'] == 'SD'
        finally:
            process.terminate(); process.wait(timeout=5)
    assert (pathlib.Path(directory) / 'workspace.0').is_file()
print('Authenticated shared HTTP host and stdio SD-journal persistence passed')
