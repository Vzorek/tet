"""Write request-level results for the same three-node protocol in either environment."""
import argparse
import csv
import json
import random
import subprocess
import time
from pathlib import Path

MISSING = 0xffffffff
FIELDS = ["backend", "block", "topology", "period_ms", "token", "seq", "offer_ms", "admission",
          "request_ms", "ack_admission", "request_hops", "ack_ms", "ack_hops", "rtt_ms", "ack_by_2s"]

def merge(lines, writer, block, topology, period, backend):
    n = 6000 // period
    token = 100 * block + 10 * (topology == "relay") + (period == 40)
    samples = {}
    for line in lines:
        if not line.startswith("ROW "):
            continue
        t, seq, role, *fields = map(int, line.split()[1:])
        assert t == token and role in (0, 2) and 0 <= seq < n and len(fields) == 7
        assert (role, seq) not in samples, "duplicate console output"
        samples[role, seq] = fields
    assert len(samples) == 2 * n, f"incomplete instrument dump: {len(samples)}/{2*n}"
    for seq in range(n):
        offer, admitted, _, _, _, ack, ahops = samples[0, seq]
        _, _, request, ack_admitted, rhops, _, _ = samples[2, seq]
        assert offer != MISSING, "missing offered request"
        assert not rhops or rhops == 1 + (topology == "relay"), "unexpected request traversal"
        assert not ahops or ahops == 1 + (topology == "relay"), "unexpected acknowledgement traversal"
        rtt = None if ack == MISSING else ack - offer
        writer.writerow([backend, block, topology, period, token, seq, offer, admitted,
                         None if request == MISSING else request, None if ack_admitted < 0 else ack_admitted,
                         rhops or None, None if ack == MISSING else ack, ahops or None, rtt,
                         int(rtt is not None and 0 <= rtt <= 2000)])

class Console:
    def __init__(self, path, transcript):
        import serial
        if not path.startswith("/run/benchd/"):
            raise ValueError("use the path provided by the three-board lease")
        self.port = serial.Serial(path, 115200, timeout=.2, write_timeout=3)
        self.stream = transcript
        self.path = path
        self.port.write(b"\n")

    def exchange(self, line, end, timeout=15):
        self.port.write((line + "\n").encode())
        self.port.flush()
        result = []
        until = time.monotonic() + timeout
        self.stream.write(f"{time.monotonic():.3f} {self.path}> {line}\n")
        while time.monotonic() < until:
            row = self.port.readline().decode(errors="replace").strip()
            if row:
                result.append(row)
                self.stream.write(f"{time.monotonic():.3f} {self.path}< {row}\n")
                if end in row:
                    result[-1] = row[row.index(end):]
                    self.stream.flush()
                    return result
        raise RuntimeError(f"console timeout for {line}: {result[-4:]}")

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--sim", type=Path)
    source.add_argument("--boards", nargs=3)
    parser.add_argument("--first", type=int, default=1)
    parser.add_argument("--last", type=int, default=10)
    parser.add_argument("--out", type=Path, required=True, help="new directory for this invocation")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=False)
    backend = "ns3" if args.sim else "c3"
    boards = []
    statuses = []
    try:
        with (args.out/"run.csv").open("w") as data, (args.out/"transcript.txt").open("w") as transcript:
            writer = csv.writer(data); writer.writerow(FIELDS)
            if args.boards:
                boards = [Console(path, transcript) for path in args.boards]
                macs = []
                for b in boards:
                    _, _, mac, power = b.exchange("info", "PROBE INFO ")[-1].split()
                    if int(power) != 8:
                        raise ValueError(f"{mac} reports transmit power {power}/4 dBm")
                    macs.append(mac)
            for block in range(args.first, args.last+1):
                order = [(top, step) for top in ("direct","relay") for step in (500,40)]
                random.Random(1700+block).shuffle(order)
                # Cross over physical issuer, relay, and echoer roles between temporal blocks.
                rotation = block % 3
                for topology, period in order:
                    token = 100 * block + 10 * (topology=="relay") + (period==40)
                    entry = dict(backend=backend, block=block, topology=topology, period_ms=period,
                                 token=token, status="started")
                    statuses.append(entry)
                    (args.out/"status.json").write_text(json.dumps(statuses,indent=2))
                    if args.sim:
                        cmd = [str(args.sim.resolve()), str(block), topology, str(period)]
                        result = subprocess.run(cmd, text=True, capture_output=True, check=True)
                        transcript.write(" ".join(cmd)+"\n"+result.stderr+result.stdout)
                        lines = result.stdout.splitlines()
                    else:
                        role = boards[rotation:] + boards[:rotation]
                        ids = macs[rotation:] + macs[:rotation]
                        masks = [[ids[2],"0"],["0","0"],[ids[0],"0"]] if topology=="direct" else [
                            [ids[1],"0"],[ids[0],ids[2]],[ids[1],"0"]]
                        entry["role_macs"] = ids
                        for i, b in enumerate(role):
                            b.exchange(f"cfg {token} {i} {period} {ids[2 if i==0 else 0]} {' '.join(masks[i])}",
                                       f"PROBE CFG {token}")
                        time.sleep(3)
                        role[0].exchange("start",f"PROBE START {token}")
                        time.sleep(9)
                        lines = []
                        for i in [0,2]:
                            lines += role[i].exchange("dump",f"PROBE END {token}")
                    merge(lines, writer, block, topology, period, backend)
                    entry["status"]="complete"; data.flush(); transcript.flush()
                    (args.out/"status.json").write_text(json.dumps(statuses,indent=2))
                    print(backend, block, topology, period, "complete",flush=True)
    finally:
        for b in boards: b.port.close()
if __name__=="__main__":
    main()
