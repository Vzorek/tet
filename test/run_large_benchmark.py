#!/usr/bin/env python3
"""Build and run the Bayou host benchmarks, writing a JSON report."""

import argparse
import datetime
import json
import os
from pathlib import Path
import platform
import subprocess
import sys
import tempfile
import time

TEST_DIR = Path(__file__).resolve().parent
GAMES = ("survival", "territory", "quest")
TARGETS = [f"bayou_benchmark_{name}" for name in (*GAMES, "storage")]


def command(*args, capture=False):
    return subprocess.run(
        [str(arg) for arg in args],
        check=True,
        text=True,
        stdout=subprocess.PIPE if capture else sys.stderr,
    ).stdout


def tool_version(*args):
    return command(*args, capture=True).splitlines()[0]


def cpu_model():
    procinfo = Path("/proc/cpuinfo")
    if procinfo.exists():
        for line in procinfo.read_text().splitlines():
            if line.startswith("model name"):
                return line.partition(":")[2].strip()
    return platform.processor() or platform.machine()


def compiler_from_cache(build):
    cache = (build / "CMakeCache.txt").read_text().splitlines()
    for line in cache:
        if line.startswith(("CMAKE_CXX_COMPILER:FILEPATH=", "CMAKE_CXX_COMPILER:STRING=")):
            return line.partition("=")[2]
    raise RuntimeError("CMake cache did not record its C++ compiler")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out-dir", type=Path, default=Path("/tmp/tet-large-benchmark"))
    parser.add_argument("--build-dir", type=Path, help="Defaults to OUT_DIR/build")
    parser.add_argument("--archive-dir", type=Path, default=TEST_DIR.parent.parent,
                        help="Parent for temporary archive files. Defaults to the repository filesystem")
    parser.add_argument("--events", type=int, default=12000, help="Owner operations per game/capacity/device profile")
    parser.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1))
    parser.add_argument("--games-only", action="store_true", help="Repeat the CPU profiles without archive I/O")
    parser.add_argument("--smoke", action="store_true", help="Run the same small profiles registered with CTest")
    args = parser.parse_args()
    if not 10000 <= args.events <= 1000000 or args.jobs < 1:
        parser.error("--events must be from 10000 to 1000000 and --jobs must be positive")

    out = args.out_dir.resolve()
    out.mkdir(parents=True, exist_ok=True)
    build = (args.build_dir or out / "build").resolve()
    command("cmake", "-S", TEST_DIR, "-B", build,
            "-DCMAKE_BUILD_TYPE=Release", "-DTET_BUILD_RUNTIME_TESTS=OFF")
    targets = TARGETS[:-1] if args.games_only else TARGETS
    command("cmake", "--build", build, "--parallel", args.jobs, "--target", *targets)

    profiles = []
    load_before = os.getloadavg()
    start = time.monotonic()
    for target in targets:
        options = ["--smoke"] if args.smoke else []
        print(f"Running {target}", file=sys.stderr)
        if target.endswith("_storage"):
            with tempfile.TemporaryDirectory(prefix=".bayou-benchmark-", dir=args.archive_dir) as archive_dir:
                output = command(build / target, *options, "--archive-dir", archive_dir, capture=True)
        else:
            output = command(build / target, *options, "--events", args.events, capture=True)
        profiles.extend(json.loads(line) for line in output.splitlines())

    elapsed = time.monotonic() - start
    load_after = os.getloadavg()
    game_profiles = [row for row in profiles if row["profile"] in GAMES]
    if not args.smoke:
        expected = {(game, devices, capacity) for game in GAMES
                    for devices in (16, 64) for capacity in (4, 16, 64, 128)}
        actual = {(row["profile"], row["devices"], row["capacity"]) for row in game_profiles}
        if expected != actual or len(game_profiles) != len(expected):
            raise RuntimeError("missing or duplicate game profiles")
        if any(row["owner_events"] != args.events for row in game_profiles):
            raise RuntimeError("wrong number of owner events in a game profile")

    report = {
        "timestamp_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "smoke": args.smoke,
        "games_only": args.games_only,
        "host": {
            "platform": platform.platform(),
            "cpu_model": cpu_model(),
            "logical_cpus": os.cpu_count(),
            "load_average_before_1m_5m_15m": load_before,
            "load_average_after_1m_5m_15m": load_after,
            "cxx": tool_version(compiler_from_cache(build), "--version"),
            "cmake": tool_version("cmake", "--version"),
            "node": tool_version("node", "--version"),
            "archive_parent_directory": str(args.archive_dir.resolve()),
            "archive_filesystem": tool_version("stat", "-f", "-c", "%T", args.archive_dir),
        },
        "build_type": "Release",
        "benchmarks_wall_seconds": elapsed,
        "owner_events_total": sum(row["owner_events"] for row in game_profiles),
        "authority_events_total": sum(row["authority_events"] for row in game_profiles),
        "profiles": profiles,
    }
    filename = ("smoke-" if args.smoke else "") + ("cpu-" if args.games_only else "") + "results.json"
    destination = out / filename
    temporary = destination.with_suffix(".json.tmp")
    temporary.write_text(json.dumps(report, indent=2) + "\n")
    temporary.replace(destination)
    print(destination)


if __name__ == "__main__":
    main()
