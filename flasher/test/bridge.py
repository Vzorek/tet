"""A leased board's port for board.mjs, as Chromium on Linux opens and drives it: JSON lines on standard input and output.

In: {"open": baud} {"close": 1} {"signals": {"dataTerminalReady": ..., "requestToSend": ...}} {"write": base64}, each with "id".
Out: {"id": ..., "error": ...} once done, {"data": base64}, {"lost": ...}.
"""
import base64
import fcntl
import json
import os
import select
import struct
import sys
import termios

path, fd, pending = sys.argv[1], None, b''
assert path.startswith('/run/benchd/'), 'only lease paths may be used'


def say(**what):
    print(json.dumps(what), flush=True)


def opened(baud):
    port = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    mode = termios.tcgetattr(port)
    mode[0] = termios.IGNPAR
    mode[1] = 0
    mode[2] = termios.CS8 | termios.CREAD | termios.CLOCAL | termios.HUPCL
    mode[3] = 0
    mode[4] = mode[5] = getattr(termios, f'B{baud}')
    termios.tcsetattr(port, termios.TCSANOW, mode)
    fcntl.ioctl(port, termios.TIOCEXCL)
    return port


def signals(wanted):
    bits = {'dataTerminalReady': termios.TIOCM_DTR, 'requestToSend': termios.TIOCM_RTS}
    for request, value in ((termios.TIOCMBIS, True), (termios.TIOCMBIC, False)):
        mask = sum(bit for name, bit in bits.items() if wanted.get(name) is value)
        if mask:
            fcntl.ioctl(fd, request, struct.pack('i', mask))


def send(data):
    while data:
        select.select([], [fd], [])
        data = data[os.write(fd, data):]


while True:
    for source in select.select([0] + ([fd] if fd is not None else []), [], [])[0]:
        if source == 0:
            pending += (got := os.read(0, 1 << 20))
            if not got:
                sys.exit()
            while b'\n' in pending:
                line, pending = pending.split(b'\n', 1)
                it = json.loads(line)
                try:
                    if 'open' in it:
                        fd = opened(it['open'])
                    elif 'close' in it and fd is not None:
                        os.close(fd)
                        fd = None
                    elif 'signals' in it:
                        signals(it['signals'])
                    elif 'write' in it:
                        send(base64.b64decode(it['write']))
                    say(id=it['id'])
                except (OSError, TypeError) as error:
                    say(id=it['id'], error=str(error))
        elif source == fd:
            try:
                data = os.read(fd, 65536)
            except BlockingIOError:
                continue
            except OSError as error:
                data = b''
            if data:
                say(data=base64.b64encode(data).decode())
            else:
                say(lost='gone')
                os.close(fd)
                fd = None
