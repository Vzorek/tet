"""Pseudo-terminals as the consoles of simulated boards: python ptys.py <how many>. JSON lines. In: {"i": board, "text": ...}, what it
prints. Out: {"pty": [paths]} first, {"i": board, "open": true or false} as a program opens or closes it, {"i": board, "line": ...} typed."""
import json
import os
import select
import sys
import tty

masters, names = [], []
for _ in range(int(sys.argv[1])):
    master, slave = os.openpty()
    tty.setraw(slave)
    names.append(os.ttyname(slave))
    os.close(slave)  # Opened and closed once, it says from now on whether anybody has it open.
    os.set_blocking(master, False)
    masters.append(master)


def say(**what):
    print(json.dumps(what), flush=True)


say(pty=names)
here = [False] * len(masters)
typed, asked = [b''] * len(masters), b''
while True:
    for i, master in enumerate(masters):
        state = select.poll()
        state.register(master, select.POLLHUP)
        now = not any(event & select.POLLHUP for _, event in state.poll(0))
        if now != here[i]:
            here[i], typed[i] = now, b''
            say(i=i, open=now)
    for source in select.select([0] + [m for m, on in zip(masters, here) if on], [], [], .02)[0]:
        if source == 0:
            got = os.read(0, 1 << 20)
            if not got:
                sys.exit()
            *lines, asked = (asked + got).split(b'\n')
            for line in lines:
                it = json.loads(line)
                # What nobody reads is lost, as on a wire.
                if here[it['i']]:
                    try:
                        os.write(masters[it['i']], it['text'].encode())
                    except OSError:
                        pass
        else:
            i = masters.index(source)
            try:
                *lines, typed[i] = (typed[i] + os.read(source, 65536)).split(b'\n')
            except OSError:
                continue
            for line in lines:
                say(i=i, line=line.decode(errors='replace').strip())
