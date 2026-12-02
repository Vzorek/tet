"""Exercise the native Bayou ESP32-C3 firmware on two already leased consoles."""

import argparse
from contextlib import ExitStack
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
import time

import serial


STATUS_FIELDS = {
    "role", "online", "time", "uptime", "recv0", "recv1", "committed", "seal0", "seal1",
    "purchases", "rejected", "resources", "committed_rejected", "factory", "visits",
    "sent", "received", "duplicates", "image", "radio_peak", "heap_baseline", "heap_free", "heap_min",
    "stack_used", "fixed", "runtime_peak", "pre_radio_heap", "overall_heap_min", "runtime_wifi_peak",
}
DURABLE_FIELDS = (
    "role", "recv0", "recv1", "committed", "seal0", "seal1", "purchases",
    "rejected", "resources", "committed_rejected", "factory", "visits",
)
MAC_ADDRESS = re.compile(r"[0-9a-f]{2}(?::[0-9a-f]{2}){5}")


class BenchError(RuntimeError):
    pass


def require(condition, message):
    if not condition:
        raise BenchError(message)


def parse_fields(line):
    return {key: int(value) if re.fullmatch(r"-?\d+", value) else value
            for key, value in re.findall(r"([a-z0-9_]+)=([^\s]+)", line)}


class Console:
    def __init__(self, path, lease, transcript, role):
        self.path = path
        self.lease = lease
        self.transcript = transcript
        self.role = role
        self.port = None
        self.buffer = b""

    def log(self, text):
        print(f"{time.monotonic():.3f} {self.role} {text}", file=self.transcript, flush=True)

    def open(self):
        self.close()
        port = serial.Serial(baudrate=115200, timeout=0.05, write_timeout=2)
        port.port = self.path
        port.dtr = False
        port.rts = False
        port.open()
        self.port = port
        self.buffer = b""

    def close(self):
        if self.port is not None:
            try:
                self.port.close()
            except (OSError, serial.SerialException) as error:
                self.log(f"close: {error}")
            finally:
                self.port = None

    def read_lines(self):
        self.buffer += self.port.read(4096)
        require(len(self.buffer) < 65536, f"{self.role}: serial line exceeds buffer limit")
        parts = self.buffer.split(b"\n")
        self.buffer = parts.pop()
        for raw in parts:
            line = raw.decode("utf8", errors="replace").strip()
            if not line:
                continue
            self.log(f"< {line}")
            require(not any(marker in line for marker in ("Guru Meditation", "abort() was called", "assert failed")),
                    f"{self.role}: firmware crashed: {line}")
            marker = line.find("BAYOU ")
            if marker >= 0:
                yield line[marker:]

    def request(self, command, *, status=False, timeout=5):
        # Discard earlier boot greetings. Every assertion uses a response to this request.
        list(self.read_lines())
        self.log(f"> {command}")
        encoded = (command + "\n").encode()
        require(self.port.write(encoded) == len(encoded), f"{self.role}: short serial write for {command!r}")
        self.port.flush()
        name = command.split()[0]
        expected = "BAYOU STATUS" if status else f"BAYOU OK {name}"
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            for line in list(self.read_lines()):
                if line == expected or line.startswith(expected + " "):
                    return True, parse_fields(line)
                if line.startswith("BAYOU ERROR "):
                    return False, parse_fields(line) | {"error": line}
        raise BenchError(f"{self.role}: no reply to {command!r}")

    def command(self, command, timeout=5):
        success, result = self.request(command, timeout=timeout)
        require(success, f"{self.role}: {command!r}: {result}")
        return result

    def status(self):
        success, result = self.request("status", status=True)
        require(success, f"{self.role}: status returned {result}")
        missing = STATUS_FIELDS.difference(result)
        require(not missing, f"{self.role}: missing status fields {sorted(missing)}")
        require(all(isinstance(result[key], int) for key in STATUS_FIELDS),
                f"{self.role}: firmware returned unexpected numeric fields: {result}")
        require(isinstance(result.get("mac"), str) and MAC_ADDRESS.fullmatch(result["mac"]),
                f"{self.role}: invalid MAC in status: {result}")
        return result

    def reset(self, command):
        self.command(command, timeout=16)
        self.close()
        result = subprocess.run(
            ["benchd", "wait-ready", self.lease, "--settle", "2s", "--timeout", "45s"],
            capture_output=True, text=True, timeout=55, check=False,
        )
        self.log(f"wait-ready: {result.stdout.strip()} {result.stderr.strip()} ({result.returncode})")
        require(result.returncode == 0, f"{self.role}: benchd wait-ready failed: {result.stderr.strip()}")
        self.open()
        return self.status()


def matching(status, fields):
    return all(status.get(key) == value for key, value in fields.items())


def assert_status(board, status, **expected):
    require(matching(status, expected),
            f"{board.role}: expected {expected}, observed { {k: status.get(k) for k in expected} }")


def check_reboot(board, before, after):
    require(after["uptime"] < before["uptime"], f"{board.role}: boot uptime did not reset")
    require(after["mac"] == before["mac"], f"{board.role}: console belongs to a different device after reboot")
    assert_status(board, after, **{key: before[key] for key in DURABLE_FIELDS})


def candidate(board, command, origin, sequence):
    fields = board.command(command)
    require(matching(fields, {"origin": origin, "sequence": sequence}) and fields.get("timestamp", 0) > 0,
            f"{board.role}: unexpected operation identity from {command}: {fields}")
    return fields


def advance_commit(authority, position, origin=None, sequence=None, timeout=15):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        success, result = authority.request("commit")
        if success:
            require(result.get("position") == position, f"authority: unexpected committed position: {result}")
            if origin is not None:
                require(matching(result, {"origin": origin, "sequence": sequence}),
                        f"authority: unexpected operation at commit position {position}: {result}")
            return result
        require(result.get("result") == "waiting", f"authority: commit failed: {result}")
        time.sleep(0.08)
    raise BenchError(f"authority: timed out waiting for commit position {position}")


def run_scenario(authority, peer, report, *, wipe, packet_budget, ram_budget, timeout):
    def observe(label):
        left, right = authority.status(), peer.status()
        report["observations"].append({"stage": label, "authority": left, "peer": right})
        print(f"{label}: receipts {(left['recv0'], left['recv1'])}/{(right['recv0'], right['recv1'])}, "
              f"commit {left['committed']}/{right['committed']}", flush=True)
        return left, right

    def await_status(label, expected):
        left, right = {}, {}
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            left, right = authority.status(), peer.status()
            report["observations"].append({"stage": label, "authority": left, "peer": right})
            if matching(left, expected) and matching(right, expected):
                return left, right
            time.sleep(0.25)
        raise BenchError(f"timeout awaiting {label}: expected {expected}; last states {left} / {right}")

    def reboot_isolated(board, other, label):
        before = board.status()
        # Ensure an uptime comparison remains meaningful even after a fresh flash.
        if before["uptime"] < 6000:
            time.sleep((6000 - before["uptime"]) / 1000)
            before = board.status()
        after = board.reset("reboot")
        checked = {"stage": label, board.role: after, other.role: other.status()}
        report["observations"].append(checked)
        check_reboot(board, before, after)
        assert_status(board, after, online=1)

    base_a, base_b = observe("initial firmware")
    require(base_a["mac"] != base_b["mac"], "both consoles yielded the same board MAC")
    authority.command("down")
    peer.command("down")
    if wipe:
        for board in (authority, peer):
            blank = board.reset("wipe")
            assert_status(board, blank, role=-1, recv0=0, recv1=0, committed=0, purchases=0, factory=0)
            board.command("down")
    else:
        for board, state in ((authority, base_a), (peer, base_b)):
            require(state["role"] == -1, f"{board.role}: use --wipe to opt into clearing this test journal")

    authority.command(f"setup 0 {base_b['mac']}")
    peer.command(f"setup 1 {base_a['mac']}")
    left, right = observe("configured and partitioned")
    assert_status(authority, left, role=0, online=0, recv0=0, recv1=0, committed=0, resources=1)
    assert_status(peer, right, role=1, online=0, recv0=0, recv1=0, committed=0, resources=1)

    # Make the authority's spend strictly later in Lamport order than the
    # peer's hidden spend. Tie-breaking at equal times would not test lateness.
    authority.command("seal 20")
    first = candidate(authority, "spend", 0, 1)
    ready, early = authority.request("commit")
    require(not ready and early.get("result") == "waiting",
            f"authority: timeout commit unexpectedly eligible immediately: {early}")
    hidden = candidate(peer, "spend", 1, 1)
    require(hidden["timestamp"] < first["timestamp"], "peer spend must precede the authority's committed operation")
    candidate(peer, "visit", 1, 2)
    peer.command("checkpoint")
    candidate(peer, "unlock", 1, 3)
    accepted, other_commit = peer.request("commit")
    require(not accepted and other_commit.get("result") == "not_authority",
            f"peer attempted to extend the authority prefix: {other_commit}")

    left, right = observe("tentative stable authorization")
    assert_status(authority, left, recv0=1, recv1=0, purchases=1, rejected=0, factory=0, visits=0, committed=0)
    assert_status(peer, right, recv0=0, recv1=3, purchases=1, rejected=0, factory=1, visits=1, committed=0)
    require(right["image"] > 0, "peer did not produce a recovery image")
    report["commits"].append(advance_commit(authority, 0, 0, 1))
    observe("authority committed while partitioned")

    reboot_isolated(peer, authority, "peer restored checkpoint and suffix")
    authority.command("up")
    view = {"online": 1, "recv0": 1, "recv1": 3, "committed": 1,
            "purchases": 1, "rejected": 1, "resources": 0, "factory": 1, "visits": 1}
    left, right = await_status("late arrival reconciled over ESP-NOW", view)
    require(all(state["sent"] > 0 and state["received"] > 0 for state in (left, right)),
            "convergence must exchange actual radio packets in both directions")

    # Let ordinary retry traffic settle before attributing an observed duplicate to the test frame.
    duplicates_before = right["duplicates"]
    quiet_since = time.monotonic()
    deadline = quiet_since + timeout
    while time.monotonic() - quiet_since < 1.8:
        require(time.monotonic() < deadline, "automatic operation retries did not settle")
        time.sleep(0.25)
        count = peer.status()["duplicates"]
        if count != duplicates_before:
            duplicates_before = count
            quiet_since = time.monotonic()
    authority.command("duplicate 1")
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        duplicate_state = peer.status()
        if duplicate_state["duplicates"] > duplicates_before:
            break
        time.sleep(0.2)
    else:
        raise BenchError("peer did not observe the explicit radio duplicate")
    left, right = observe("duplicate delivered and ignored")
    assert_status(authority, left, **view)
    assert_status(peer, right, **view)
    report["duplicate_counter_increase"] = right["duplicates"] - duplicates_before

    authority.command("seal 1000")
    peer.command("seal 1000")
    await_status("seals exchanged", view | {"seal0": 1000, "seal1": 1000})
    report["commits"].append(advance_commit(authority, 1, 1, 1))
    for position in range(2, 4):
        report["commits"].append(advance_commit(authority, position, 1, position))
    view.update(committed=4, committed_rejected=1, seal0=1000, seal1=1000)
    await_status("committed prefix converged", view)

    authority.command("checkpoint")
    peer.command("down")
    reboot_isolated(authority, peer, "authority restored committed checkpoint")
    peer.command("up")
    await_status("post-reboot convergence", view)

    # Fill the firmware's complete 16-operation history. This measures the
    # bounded configuration at capacity, not just the four-operation example.
    for sequence in range(2, 14):
        candidate(authority, "visit", 0, sequence)
    view.update(recv0=13, visits=13)
    await_status("full tentative history converged", view)
    for board in (authority, peer):
        before = board.status()
        accepted, refusal = board.request("visit")
        require(not accepted and refusal.get("result") == "full",
                f"{board.role}: full history accepted another operation: {refusal}")
        after = board.status()
        assert_status(board, after, **{key: before[key] for key in DURABLE_FIELDS})
        require(after["image"] == before["image"], "capacity refusal changed the durable image")
    observe("capacity refusal leaves history and effects unchanged")
    for position in range(4, 16):
        report["commits"].append(advance_commit(authority, position, 0, position - 2))
    view.update(committed=16)
    await_status("full committed history converged", view)
    peer.command("checkpoint")
    authority.command("down")
    reboot_isolated(peer, authority, "full history restored from flash")
    authority.command("up")
    await_status("full history post-reboot convergence", view)

    quiet_before = observe("quiet full-history baseline")
    quiet_start = time.monotonic()
    while time.monotonic() - quiet_start < 60:
        time.sleep(2)
        observe("quiet full-history sample")
    quiet_after = observe("quiet full-history final")
    elapsed = time.monotonic() - quiet_start
    report["quiet_packets_per_second"] = sum(after["sent"] - before["sent"]
        for before, after in zip(quiet_before, quiet_after)) / elapsed
    report["quiet_heap_loss"] = [before["heap_free"] - after["heap_free"]
        for before, after in zip(quiet_before, quiet_after)]
    require(report["quiet_packets_per_second"] < 15, "idle native anti-entropy did not settle")
    require(all(loss < 2000 for loss in report["quiet_heap_loss"]), "native heap kept growing while idle")

    measurements = [state for event in report["observations"] for key, state in event.items()
                    if key in ("authority", "peer")]
    report["packet_peak"] = max(state["radio_peak"] for state in measurements)
    report["runtime_peak"] = max(state["runtime_peak"] for state in measurements)
    report["runtime_wifi_peak"] = max(state["runtime_wifi_peak"] for state in measurements)
    report["max_received_operations"] = max(state["recv0"] + state["recv1"] for state in measurements)
    report["packet_budget"] = packet_budget
    report["ram_budget"] = ram_budget
    require(0 < report["packet_peak"] <= packet_budget, f"radio packet budget exceeded or unmeasured: {report['packet_peak']}")
    require(0 < report["runtime_peak"] <= ram_budget, f"runtime RAM budget exceeded or unmeasured: {report['runtime_peak']}")
    require(0 < report["runtime_wifi_peak"] <= ram_budget,
            f"runtime + Wi-Fi RAM budget exceeded or unmeasured: {report['runtime_wifi_peak']}")


def lease_for(paths, explicit):
    leases = []
    for path in paths:
        require(path.startswith("/run/benchd/") and ".." not in Path(path).parts,
                "pass the exact /run/benchd/ console paths returned by the lease")
        matches = [match.group(1) for part in Path(path).parts
                   if (match := re.fullmatch(r"(?:c[0-9]+-)?l([0-9]+)", part))]
        require(len(matches) == 1, f"cannot identify the owning lease in {path}")
        leases.extend(matches)
    require(len(set(paths)) == len(paths) and len(set(leases)) == 1,
            "use separate console paths from one Benchd lease")
    require(explicit is None or explicit == leases[0], "the console paths do not belong to --lease")
    return leases[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--authority", required=True, help="first leased console path")
    parser.add_argument("--peer", required=True, help="second leased console path")
    parser.add_argument("--lease", default=os.environ.get("BENCHD_LEASE"))
    parser.add_argument("--log-dir", type=Path)
    parser.add_argument("--wipe", action="store_true", help="clear this test firmware's journal and setup on both leased boards")
    parser.add_argument("--packet-budget", type=int, default=192)
    parser.add_argument("--ram-budget", type=int, default=60 * 1024)
    parser.add_argument("--timeout", type=float, default=30)
    args = parser.parse_args()
    lease = lease_for((args.authority, args.peer), args.lease)
    require(args.packet_budget > 0 and args.ram_budget > 0 and args.timeout > 0, "budgets and timeout must be positive")
    output = args.log_dir if args.log_dir is not None else Path(tempfile.mkdtemp(prefix="tet-native-bench-"))
    output.mkdir(parents=True, exist_ok=True)
    report = {"ok": False, "lease": lease, "observations": [], "commits": []}
    print(f"Bench reports: {output}", flush=True)
    try:
        with ExitStack() as cleanup:
            boards = []
            for path, role in ((args.authority, "authority"), (args.peer, "peer")):
                transcript = cleanup.enter_context((output / f"{role}.log").open("w", encoding="utf8"))
                board = Console(path, lease, transcript, role)
                cleanup.callback(board.close)
                board.open()
                boards.append(board)
            run_scenario(*boards, report, wipe=args.wipe, packet_budget=args.packet_budget,
                         ram_budget=args.ram_budget, timeout=args.timeout)
            report["ok"] = True
    except (BenchError, serial.SerialException, OSError, subprocess.SubprocessError) as error:
        report["error"] = str(error)
        print(f"FAIL: {error}", flush=True)
    finally:
        (output / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf8")
    if report["ok"]:
        print(f"PASS: peak frame {report['packet_peak']} B, runtime {report['runtime_peak']} B, "
              f"runtime + Wi-Fi {report['runtime_wifi_peak']} B", flush=True)
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
