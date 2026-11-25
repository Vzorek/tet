#!/usr/bin/env python3
"""Run with Python containing pyserial/esptool and four CURRENT benchd lease paths.
Claims/releases are the caller's responsibility. Destructively erases only tet_log
and flashes the specified test firmware on those leased boards.
"""
import argparse, hashlib, json, pathlib, re, subprocess, sys, time
import serial

p = argparse.ArgumentParser(description=__doc__)
for role in ('north', 'south', 'west', 'entrance'):
    p.add_argument('--' + role, required=True)
p.add_argument('--firmware', default='/tmp/tet-firmware')
p.add_argument('--build', default='/tmp/tet-hardware-build')
p.add_argument('--evidence', required=True)
p.add_argument('--isolate-existing', action='store_true', help='Require existing Tet firmware to acknowledge isolation before erasing any journal')
a = p.parse_args()
roles = ('north', 'south', 'west', 'entrance')
paths = {r: getattr(a, r) for r in roles}
if any(not v.startswith('/run/benchd/') for v in paths.values()):
    p.error('Only current benchd lease paths are accepted')
out = pathlib.Path(a.evidence)
out.mkdir(parents=True, exist_ok=True)
log = (out / 'transcript.txt').open('w', buffering=1)
def emit(s):
    line = f'{time.monotonic():.3f} {s}'
    print(line, flush=True)
    log.write(line + '\n')
ports, buffers, statuses, ready = {}, {}, {}, {}
checks = []
def check(name, condition, detail=None):
    checks.append({'test': name, 'passed': bool(condition), 'detail': detail})
    emit(f'CHECK {name}: {condition} {detail}')
    if not condition:
        raise AssertionError(name)
def pump(seconds):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        for r, port in ports.items():
            buffers[r] += port.read(port.in_waiting or 1).decode(errors='replace')
            while '\n' in buffers[r]:
                line, buffers[r] = buffers[r].split('\n', 1)
                line = line.strip()
                emit(f'{r}: {line}')
                if 'TET FAIL' in line or 'Guru Meditation' in line:
                    raise RuntimeError(line)
                # USB boot output may end mid-line before the first command reply.
                if 'TET ' in line:
                    line = line[line.index('TET '):]
                if line.startswith('TET READY '):
                    ready[r] = line.split()[-1]
                if line.startswith('TET STATUS '):
                    head, output = line.split(' output=', 1)
                    values = dict(re.findall(r'(\w+)=(\S+)', head))
                    statuses[r] = {k: int(v) if v.isdigit() else v for k, v in values.items()}
                    statuses[r]['output'] = json.loads(output)
        time.sleep(.01)
def cmd(r, c):
    emit(f'COMMAND {r} {c}')
    ports[r].write(c.encode())
    ports[r].flush()
    pump(.3)
def status(r):
    statuses.pop(r, None)
    cmd(r, 's')
    end = time.monotonic() + 5
    while r not in statuses and time.monotonic() < end:
        pump(.1)
    return statuses[r].copy()
def unlocked():
    return status('entrance')['output']['unlocked']
def restart_entrance(name, records, replay, expected):
    # Stop all senders so reboot recovery cannot be masked by radio repair.
    for r in roles[:-1]: cmd(r, 'd')
    ready.pop('entrance', None)
    cmd('entrance', 'r')
    end = time.monotonic() + 15
    while 'entrance' not in ready and time.monotonic() < end: pump(.2)
    s = status('entrance')
    check(name, s['checkpoint'] == 1 and s['replay'] == replay and s['records'] == records and s['output']['unlocked'] == expected, s)
    for r in roles[:-1]: cmd(r, 'g')
try:
    manifest = {'paths': paths, 'images': {}}
    for r in roles:
        image = pathlib.Path(a.firmware) / {'north':'north.bin','south':'south-station.bin','west':'west-station.bin','entrance':'entrance.bin'}[r]
        data = image.read_bytes()
        identity = 'entrance' if r == 'entrance' else r + '-station'
        assert identity.encode() + b'\0' in data
        if r != 'entrance': assert ('{"button":"' + r + '"}').encode() in data
        manifest['images'][r] = {'file':str(image), 'sha256':hashlib.sha256(data).hexdigest(), 'identity':identity}
    for name in ('bootloader/bootloader.bin', 'partition_table/partition-table.bin'):
        data = (pathlib.Path(a.build) / name).read_bytes()
        manifest['images'][name] = {'sha256': hashlib.sha256(data).hexdigest()}
    (out / 'manifest.json').write_text(json.dumps(manifest, indent=2))
    if a.isolate_existing:
        for r in roles:
            with serial.Serial(paths[r], 115200, timeout=.1) as port:
                port.write(b'd')
                response = b''
                deadline = time.monotonic() + 5
                while b'TET ISOLATED' not in response and time.monotonic() < deadline:
                    response += port.read(4096)
                emit(f'PRE-ISOLATE {r}: {response.decode(errors="replace")}')
                if b'TET ISOLATED' not in response:
                    raise RuntimeError(f'{r} did not acknowledge pre-flash isolation')
    for r in roles:
        base = [sys.executable, '-m', 'esptool', '--chip', 'esp32c3', '--port', paths[r]]
        for args in (['erase-region', '0x290000', '0x80000'], ['write-flash', '--flash-size', '4MB', '0x0', a.build+'/bootloader/bootloader.bin', '0x8000', a.build+'/partition_table/partition-table.bin', '0x10000', manifest['images'][r]['file']]):
            emit(f'FLASH {r}: {args}')
            result = subprocess.run(base + args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            emit(result.stdout)
            result.check_returncode()
    for r in roles:
        ports[r] = serial.Serial(paths[r], 115200, timeout=0)
        buffers[r] = ''
    pump(2)
    for r in roles:
        s = status(r)
        check('identity '+r, s['id'] == manifest['images'][r]['identity'] and s['records'] == 0, s)
    check('initial locked', unlocked() is False)
    cmd('north', 'p'); cmd('south', 'p'); pump(2)
    s = status('entrance')
    check('north+south propagated, still locked', s['records'] == 2 and s['accepted'] == 2 and s['output']['unlocked'] is False, s)
    # Checkpoint incomplete state; west will form a meaningful recovery suffix.
    cmd('entrance', 'c')
    check('incomplete checkpoint appended', status('entrance')['records'] == 3)
    cmd('entrance', 'd'); cmd('west', 'p'); pump(2)
    s = status('entrance')
    check('partition blocks west', s['records'] == 3 and s['output']['unlocked'] is False, s)
    cmd('entrance', 'g'); pump(3)
    s = status('entrance')
    check('rejoin unlocks by radio', s['records'] == 4 and s['accepted'] == 3 and s['output']['unlocked'] is True, s)
    restart_entrance('checkpoint plus meaningful suffix recovery without peers', 4, 1, True)
    before = {r:status(r) for r in roles}
    pump(5)
    after = {r:status(r) for r in roles}
    for r in roles:
        check('duplicate gossip '+r, after[r]['records'] == before[r]['records'] and after[r]['duplicates'] > before[r]['duplicates'] and after[r]['rejected'] == 0, {'before':before[r], 'after':after[r]})
    cmd('entrance', 'c')
    check('complete checkpoint appended', status('entrance')['records'] == 5)
    restart_entrance('complete checkpoint recovery without peers', 5, 0, True)
    before = status('entrance'); pump(3); after = status('entrance')
    check('dedup after latest checkpoint recovery', after['records'] == before['records'] and after['duplicates'] > before['duplicates'] and after['rejected'] == 0, {'before':before,'after':after})
    emit('ALL TESTS PASSED')
except BaseException as error:
    emit(f'RUN FAILED: {type(error).__name__}: {error}')
    raise
finally:
    for port in ports.values(): port.close()
    (out / 'checks.json').write_text(json.dumps(checks, indent=2))
    log.close()
