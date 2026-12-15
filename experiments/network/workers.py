#!/usr/bin/env python3
"""Stage and run the native ns-3 executable on worker machines over SSH (WORKERS.md)."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import tarfile
import tempfile

HERE = Path(__file__).resolve().parent
# The machine to go through, as [user@]host; unset, the workers are reached directly.
JUMP = os.environ.get("NETWORK_JUMP")

def worker(host, command, **kwargs):
    # Through a jump host, the second SSH client runs there and uses its prepared identity.
    options = ["-o", "BatchMode=yes", "-o", "ConnectTimeout=12"]
    cmd = ["ssh", *options, host, command]
    if JUMP:
        cmd = ["ssh", *options, JUMP, shlex.join(cmd)]
    return subprocess.run(cmd, check=True, **kwargs)

def bundle(root, binary, packages):
    binary = binary.resolve(strict=True)
    lib = root / "lib"
    lib.mkdir()
    shutil.copy(binary, root / "tet_network_eval")
    listing = subprocess.check_output(["ldd", binary], text=True)
    if "not found" in listing:
        raise ValueError(listing)
    for line in listing.splitlines():
        match = re.search(r"(?:=>\s+|^\s*)(/\S+) \(", line)
        if match:
            source = Path(match.group(1))
            shutil.copyfile(source, lib / source.name)
            (lib / source.name).chmod(0o755)
    loader = next(lib.glob("ld-linux*.so*"))
    launcher = root / "launcher"
    launcher.write_text('#!/bin/sh\nset -eu\nbase=$(dirname "$0")\nexec "$base/lib/' + loader.name
                        + '" --library-path "$base/lib" "$@"\n')
    launcher.chmod(0o755)
    shutil.copytree(packages, root / "packages")
    shutil.copy(HERE / "run_grid.py", root)
    shutil.copytree(HERE / "config", root / "config")
    sums = {}
    for entry in sorted(root.rglob("*")):
        if entry.is_file():
            sums[str(entry.relative_to(root))] = hashlib.sha256(entry.read_bytes()).hexdigest()
    (root / "artifact-sha256.json").write_text(json.dumps(sums, indent=2) + "\n")

def stage(args, path):
    with tempfile.TemporaryDirectory() as tmp:
        base = Path(tmp)
        bundle(base, args.binary, args.packages)
        with tempfile.TemporaryFile() as output:
            with tarfile.open(fileobj=output, mode="w:gz", compresslevel=2) as archive:
                archive.add(base, arcname=".")
            for host in args.host:
                output.seek(0)
                # Refuse to overwrite any existing deployment and its raw measurements.
                worker(host, f"umask 077; mkdir {path} && tar -xzf - -C {path}", stdin=output)

def run(args, path):
    if len(args.host) != 1:
        raise ValueError("use one invocation per worker for simultaneous shards")
    host = args.host[0]
    argv = ["python3", "run_grid.py", "--binary", f"{path}/tet_network_eval",
            "--packages", f"{path}/packages", "--out", f"{path}/raw",
            "--launcher", f"{path}/launcher", "--seeds", args.seeds,
            "--jobs", str(args.jobs), "--shards", str(args.shards),
            "--shard-index", str(args.shard_index), "--configs",
            *[f"config/{c}.json" for c in args.config]]
    if args.case:
        argv.extend(["--case", *args.case])
    worker(host, f"cd {path} && " + shlex.join(argv))

def fetch(args, path):
    host = args.host[0]
    if len(args.host) != 1:
        raise ValueError("pull one worker at a time")
    dest = args.archive.resolve()
    dest.parent.mkdir(parents=True, exist_ok=True)
    with dest.open("xb") as output:
        try:
            members = ["raw"]
            if args.case:
                if any(not re.fullmatch(r"[a-zA-Z0-9][a-zA-Z0-9_.-]*", case) for case in args.case):
                    raise ValueError("invalid case directory")
                members = [f"raw/{case}" for case in args.case]
            worker(host, shlex.join(["tar", "-czf", "-", "-C", path, "artifact-sha256.json", *members]),
                   stdout=output)
        except BaseException:
            output.close()
            dest.unlink()
            raise

def status(args, path):
    script = """from pathlib import Path
import collections, json, socket
counts=collections.defaultdict(collections.Counter)
for file in Path("raw").glob("*/*/status.json"):
    row=json.loads(file.read_text())
    counts[row["case"]][row["status"]] += 1
print(json.dumps({"host":socket.gethostname(),"cases":counts},sort_keys=True))
"""
    for host in args.host:
        worker(host, f"cd {path} && python3 -", input=script, text=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", nargs="+", required=True,
                        type=lambda s: s if re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9@._-]*", s) else parser.error("invalid host"))
    parser.add_argument("--tag", required=True, type=lambda s: s if re.fullmatch(r"[a-z0-9-]+",s)
                        else parser.error("use lowercase letters, digits and hyphens for the tag"))
    sub = parser.add_subparsers(dest="action",required=True)
    sub.add_parser("status")
    st = sub.add_parser("stage")
    st.add_argument("--binary", type=Path, required=True)
    st.add_argument("--packages", type=Path, required=True, help="directory containing flag-race/")
    runp = sub.add_parser("run")
    runp.add_argument("--seeds", default="1-10")
    runp.add_argument("--jobs", default=16, type=int)
    runp.add_argument("--shards", default=2, type=int)
    runp.add_argument("--shard-index", required=True, type=int)
    runp.add_argument("--config", nargs="+", required=True)
    runp.add_argument("--case", nargs="+")
    ft = sub.add_parser("fetch")
    ft.add_argument("--archive", required=True, type=Path)
    ft.add_argument("--case", nargs="+", help="collect a finished subset of case directories")
    args = parser.parse_args()
    path = "/tmp/tet-network-" + args.tag
    {"stage":stage,"run":run,"fetch":fetch,"status":status}[args.action](args,path)

if __name__ == "__main__":
    main()
