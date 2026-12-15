# Reproduce the network evaluation

Use a Linux x86-64 host with a C++20 toolchain, CMake 3.20+, Ninja, Git, rsync, Node.js 24+, npm and Python 3.11+. Run commands from the Tet checkout containing this experiment. Keep the experiment support files from the same directory snapshot. CMake builds the actual header-only Tet runtime, Chronicler, mJaculus and the Schwi ESP-NOW ns-3 adapter. The driver requires ns-3.

| Input | Revision or SHA-256 |
| --- | --- |
| Tet under evaluation | c191de69fa92327ba6af632ea77b64a59d415300 |
| Bricks, including Schwi, Disnet Mesh and mJaculus | f33ea108c066bf7c2a2190baa22d56a2c20baf79 |
| ns-3.44 | 43dce6710b8df69685e3479c1d33a571dda714ea |
| mQuickJS | 7dbcb772e3370951dda120de9ce38a749b5ca6eb |
| Built Flag Race package, 13,246 bytes | 0b62b3460f8a5d271c418315ad929bbc1d3f2cba152c824124c2a1fed6580857 |

The production executable has SHA-256 `2d6105766d46c64a80c63bed6ed3bb14c45cb4fc2324d2cf67639e0a3927de61`. Each raw run records this identifier. A fresh build on another host may produce different debug paths, compiler code or ELF metadata. [REVISIONS.json](REVISIONS.json) records the source tree, game, executable, library and tool identities from the actual study. Run [provenance.py](provenance.py) with the build and dependency checkout paths to generate the same fields for a reproduction.

## Prepare a clean Tet checkout

This experiment directory includes fixture.patch. When reproducing from a clean checkout of the Tet revision above, copy the experiment directory into experiments/network and apply its shared field fixture and observer hooks once from the Tet root.

```bash
git apply --check experiments/network/fixture.patch && git apply experiments/network/fixture.patch
```

The supplied workspace already contains the fixture. Verify that state with `git apply --reverse --check experiments/network/fixture.patch`. The traffic interventions are generated in the evaluator build directory from pinned headers.

## Build

In the commands below, choose a new directory for the dependencies. Each clone and build uses its own subdirectory.

```bash
export E="$PWD/experiments/network"
export DEPS="$PWD/build/network-deps"
export BUILD_DIR="$PWD/build/network-eval"
export NS3_PREFIX="$DEPS/ns3-install"
mkdir -p "$DEPS"
git clone --branch ns-3.44 --depth 1 https://github.com/nsnam/ns-3-dev-git.git "$DEPS/ns3"
test "$(git -C "$DEPS/ns3" rev-parse HEAD)" = 43dce6710b8df69685e3479c1d33a571dda714ea
cmake -G Ninja -S "$DEPS/ns3" -B "$DEPS/ns3-build" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$NS3_PREFIX" '-DNS3_ENABLED_MODULES=wifi;mobility;propagation' \
  -DNS3_EXAMPLES=OFF -DNS3_TESTS=OFF -DNS3_ASSERT=ON -DNS3_LOG=ON
cmake --build "$DEPS/ns3-build" --parallel 4
cmake --install "$DEPS/ns3-build"
"$E/build.sh"
sha256sum "$BUILD_DIR/packages/flag-race/package.bin"
```

By default CMake fetches the Bricks pin from Tet's bricks.commit and mQuickJS from the Bricks CMake file. To reuse offline checkouts, set BRICKS_DIR and MQUICKJS_DIR to the corresponding Git worktrees. The build script checks their HEADs. It copies the game compiler and game sources into the build directory, installs the locked npm packages there, compiles the CLI and generates the game package. Set JOBS to adjust C++ build parallelism. DEPS_ONLY=ON prepares the native libraries and game package independently. Run build.sh with the default DEPS_ONLY=OFF for the executable.

For this study the local build used GCC 16.2.1, CMake 4.5.1, Ninja 1.13.2, Node.js 24.22.2 and npm 11.19.1. The ns-3 Release build enabled runtime assertions and log support. Its cache identified the clean source checkout and installation prefix. Each invocation starts a new process to isolate ns-3 global state. The production binary accepts --packages, --out, --scenario, --seed and the scenario arguments in the machine-readable configuration files.

## Run

A small local pilot for the 10-device heavy workload uses a seed outside the production grid.

```bash
python3 "$E/run_grid.py" --binary "$BUILD_DIR/tet_network_eval" \
  --packages "$BUILD_DIR/packages" --configs "$E/config/scale.json" \
  --case scale-10-heavy --seeds 3141 --jobs 1 --out "$PWD/build/pilot"
```

The complete simulation comparison uses ten paired seeds. Point --out at a fresh directory. More workers shorten the sweep, particularly for the 100-device and long mobility cases. A cold download may be required for the initial build.

```bash
python3 "$E/run_grid.py" --binary "$BUILD_DIR/tet_network_eval" \
  --packages "$BUILD_DIR/packages" --configs "$E"/config/{propagation,ttl,scale,traffic}.json \
  --seeds 1-10 --jobs 4 --out "$PWD/build/network-production"
```

Each case and seed has one directory containing raw CSVs, stdout.log, stderr.log and status.json. Status includes the complete invocation, host, seed, binary and package hashes, wall time and process exit status. Simulator-level delivery failures and unfinished operations remain in the measurement tables. The launcher retains partial files on process failure or wall timeout (default four hours). --resume skips matching successful cases and reports existing incomplete cases. Rerun failures in a separate directory and preserve both attempts.

On two workers use identical arguments and case/config order, passing --shards 2 and a distinct --shard-index (0 or 1) to each. Case/seed combinations are divided by sequence number modulo two. If workers need a bundled loader, --launcher accepts an executable which takes the binary and the remaining CLI arguments. Use the same binary and package hashes on all workers. The scripts need no cluster service or account details for local reproduction.


## Independent rebuild check

The clean-checkout test extracted the baseline with `git archive`, created independent Git metadata in the archive directory, copied the experiment sources and applied fixture.patch. The fresh source tree matched all 21 source and configuration hashes. Building it against the pinned dependencies regenerated the identical 13,246-byte game package. For traffic-current seed 101, all ten measurement CSVs matched the final pilot byte for byte, including application operations, package progress, frame reception and per-device PHY occupancy. The sole differing configuration value was the package directory path. The rebuilt executable had a different ELF hash. [Comparison and individual CSV digests](validation/clean-rebuild.json)

The experiment's .gitignore overrides the repository's build* rule for build.sh. The build script, CMake files, source and configuration files, runner and fixture patch all appear in the Git file inventory.
