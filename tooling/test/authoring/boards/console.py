"""Holds a board's console for a whole run on boards, and lends it to others: a program that wants a serial port gets the pseudo-terminal
this makes (`tet root --port`), a browser the board's port as Chromium opens it (as flasher/test/bridge.py), and the run types and
reads beside them. What the run types goes between two requests of the program at the pseudo-terminal, which is kept waiting until it is
answered and never sees that answer. The port stays open throughout, as opening an ESP32-C3's own USB resets it.

    python console.py <port> <log file>

The port is a path, or usb:serial=<serial> or usb:socket=<where it is plugged in>, looked up again each time, as its number changes.

JSON lines. In, each with an "id": {"say": line}, {"reset": 1}, {"close": 1}, {"open": baud}, {"signals": {"dataTerminalReady": ...,
"requestToSend": ...}}, {"write": base64}, {"raw": true}. Out: {"pty": path} first, {"line": ...} for each the board prints, {"data":
base64} after "raw", {"lost": ...} and {"back": 1}, and {"id": ..., "error": ...} once done.
"""
import base64
import fcntl
import json
import os
import re
import select
import sys
import termios
import time
import tty

import serial

path, log = sys.argv[1], open(sys.argv[2], 'a', buffering=1)
by_usb = re.fullmatch('usb:(serial|socket)=(.+)', path)
assert by_usb or path.startswith(os.environ.get('TET_BOARDS_LEASES', '/run/benchd/')), 'only lease paths, and boards of the map, may be used'
began = time.monotonic()
master, slave = os.openpty()
tty.setraw(slave)
name = os.ttyname(slave)
os.close(slave)  # So that the pseudo-terminal says whether anybody has it open.
os.set_blocking(master, False)
port, wanted, raw, retry = None, 115200, False, 0.0
said = []  # What the run types, until it is its turn: (line, id).
awaited, held = None, None  # Until when the program at the pseudo-terminal, and the run, wait for an answer.
typed, printed, asked = b'', b'', b''  # Unfinished lines: from the pseudo-terminal, from the board, of this program's input.


def say(**what):
    print(json.dumps(what), flush=True)


def note(mark, text):
    log.write(f'{time.monotonic() - began:9.3f} {mark} {text}\n')


def find():
    """Where the port is now, as ports.mjs finds it."""
    if not by_usb:
        return path
    root = os.environ.get('TET_BOARDS_SYS', '/sys') + '/class/tty/'
    for name in os.listdir(root):
        at = os.path.realpath(root + name + '/device')
        while re.match('tty(ACM|USB)', name) and at != '/':
            if os.path.exists(at + '/idVendor'):
                if by_usb[1] == 'socket':
                    has = os.path.basename(at)
                else:
                    has = open(at + '/serial').read().strip() if os.path.exists(at + '/serial') else ''
                if has == by_usb[2]:
                    return os.environ.get('TET_BOARDS_DEV', '/dev') + '/' + name
                break
            at = os.path.dirname(at)
    raise OSError('it is not plugged in')


def open_port(baud):
    global port, wanted
    wanted = baud
    port = serial.Serial(find(), baud, timeout=0, exclusive=True)
    if os.ttyname(port.fileno()).startswith('/dev/tty'):  # A pseudo-terminal would keep this after it is closed.
        fcntl.ioctl(port.fileno(), termios.TIOCEXCL)  # Nobody else opens it meanwhile.


def lose(why):
    global port, retry
    try:
        port.close()
    except (OSError, serial.SerialException):
        pass
    port, retry = None, time.monotonic() + .3
    note('!', f'port lost: {why}')
    say(lost=str(why))


def send(data):
    if port is None:
        raise OSError('the port is not open')
    for line in data.split(b'\n'):
        if line.strip():
            note('>', line.decode(errors='replace').strip())
    port.write(data)
    port.flush()


answer = re.compile('TET (OK|STATUS|STATE|ERROR [a-z]+:)')
answers = re.compile('TET (?!OUTPUT|READY|ROLE|BLINK|WARNING|RESTARTING|FAIL|ERROR [A-Z])')


def pass_on(data):
    if raw:
        say(data=base64.b64encode(data).decode())
    if attached():
        try:
            os.write(master, data)
        except OSError:
            pass  # Whoever has it does not read.


def heard(data):
    global printed, awaited, held
    *lines, printed = (printed + data).split(b'\n')
    for line in lines:
        text = line.decode(errors='replace').strip()
        if held is None or not answers.search(text):
            pass_on(line + b'\n')
        if answer.search(text):
            if held is not None:
                held = None
            else:
                awaited = None
        if text:
            note('<', text)
            say(line=text)


def attached():
    state = select.poll()
    state.register(master, select.POLLHUP)
    return not any(event & select.POLLHUP for _, event in state.poll(0))


def do(it):
    global wanted, raw, port, awaited
    if 'say' in it:
        said.append((it['say'].encode() + b'\n', it['id']))
    elif 'reset' in it:
        # As its reset button: DTR released, so that it boots its program, and RTS pulses its reset line.
        port.dtr = False
        port.rts = True
        time.sleep(.2)
        port.rts = False
    elif 'close' in it:
        wanted = None
        if port is not None:
            port.close()
        port = None
    elif 'open' in it:
        open_port(it['open'])
    elif 'signals' in it:
        for key, line in (('dataTerminalReady', 'dtr'), ('requestToSend', 'rts')):
            if key in it['signals']:
                setattr(port, line, bool(it['signals'][key]))
    elif 'write' in it:
        data = base64.b64decode(it['write'])
        send(data)
        if b'\n' in data:
            awaited = time.monotonic() + 3
    elif 'raw' in it:
        raw = it['raw']


open_port(115200)
# Until now the host's terminal echoed what the board printed back to it: end that line.
port.write(b'\n')
say(pty=name)

while True:
    if port is None and wanted and time.monotonic() > retry:
        try:
            open_port(wanted)
            note('!', 'port back')
            say(back=1)
        except (OSError, serial.SerialException):
            retry = time.monotonic() + .3
    now = time.monotonic()
    if held is not None and now > held:
        held = None
    if said and held is None and (awaited is None or now > awaited):
        line, number = said.pop(0)
        try:
            send(line)
            held = now + 1
            say(id=number)
        except (OSError, AttributeError, serial.SerialException) as error:
            say(id=number, error=str(error))
    here = attached()
    sources = [0] + ([port.fileno()] if port is not None else []) + ([master] if here and held is None and not said else [])
    for source in select.select(sources, [], [], .05)[0]:
        if source == 0:
            got = os.read(0, 1 << 20)
            if not got:
                sys.exit()
            *lines, asked = (asked + got).split(b'\n')
            for line in lines:
                it = json.loads(line)
                try:
                    do(it)
                    if 'say' not in it:
                        say(id=it['id'])
                except (OSError, AttributeError, termios.error, serial.SerialException) as error:
                    say(id=it['id'], error=str(error))
        elif source == master:
            try:
                # Whole lines only, so that what the run types never lands in the middle of one.
                *lines, typed = (typed + os.read(master, 65536)).split(b'\n')
                for line in lines:
                    send(line + b'\n')
                    awaited = time.monotonic() + 3
            except OSError:
                typed = b''
        elif port is not None:
            try:
                data = port.read(65536)
                if data:
                    heard(data)
            except (OSError, serial.SerialException) as error:
                lose(error)
