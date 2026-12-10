"""Exercise optional Studio streaming, isolation headers and the build-listed file restriction."""
import hashlib, http.client, pathlib, socket, subprocess, sys, tempfile, time
exe=sys.argv[1]
with socket.socket() as sock:
    sock.bind(('127.0.0.1',0)); port=sock.getsockname()[1]
with tempfile.TemporaryDirectory() as directory:
    root=pathlib.Path(directory); web=root/'web'; (web/'studio/assets').mkdir(parents=True)
    payload=b'const test=1;\n'*1000000
    (web/'studio/assets/test.js').write_bytes(payload)
    (web/'studio/index.html').write_text('<h1>Studio</h1>')
    for name in ['theme.json','unlisted.json','bad-type.js','source.ts']:(web/'studio/assets'/name).write_text('{}')
    (web/'studio/hosted-files.txt').write_text('assets/test.js\ttext/javascript\nassets/theme.json\tapplication/json\n'
        'assets/bad-type.js\ttext/javascript\r\nindex.html\ttext/html; charset=utf-8\n../outside.js\ttext/javascript\n')
    p=subprocess.Popen([exe,str(root/'workspace'),str(web),str(port)],stdout=subprocess.DEVNULL)
    try:
        for _ in range(100):
            try:
                with socket.create_connection(('127.0.0.1',port),timeout=.1):break
            except OSError:time.sleep(.03)
        def request(path):
            c=http.client.HTTPConnection('127.0.0.1',port,timeout=10);c.request('GET',path);r=c.getresponse();data=r.read();result=(r.status,dict(r.getheaders()),data);c.close();return result
        code,headers,data=request('/studio/assets/test.js');assert code==200;assert hashlib.sha256(data).digest()==hashlib.sha256(payload).digest()
        assert headers['Cross-Origin-Opener-Policy']=='same-origin';assert headers['Cross-Origin-Embedder-Policy']=='require-corp'
        assert request('/studio/')[0]==200
        code,headers,data=request('/studio/assets/theme.json');assert code==200 and headers['Content-Type']=='application/json' and data==b'{}'
        for path in ['/studio/assets/../index.html','/studio/assets/%2e%2e/index.html','/studio/assets/unlisted.json','/studio/assets/bad-type.js',
                     '/studio/assets/source.ts','/studio/hosted-files.txt','/studio/../outside.js','/studio/compiler/unknown.js','/studio/source.ts']:
            assert request(path)[0]==404,path
        print('Studio host: large streamed assets, isolation headers and build-listed paths passed')
    finally:p.terminate();p.wait(timeout=5)
