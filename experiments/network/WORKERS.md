# Running on worker machines

`workers.py` opens an SSH session to each worker named with `--host` for every operation. With `NETWORK_JUMP=[user@]host` it goes through that machine in a nested session: the jump host relays bytes and SSH commands. Simulations, unpacking and the Python campaign runner execute on the worker. The second SSH client uses the worker identity configured on the jump host. The local SSH client needs an unlocked identity for the first hop.

Build the executable and game package locally as documented in the README. From the repository root, choose a unique deployment tag. The staging command sends the evaluation binary, its dynamically linked runtime (including the Linux loader), generated game package, configurations and runner. Matching the runtime permits comparisons across hosts with different system C libraries. Each worker records the exact SHA-256 values in `artifact-sha256.json`. The two workers need Linux on the same instruction-set architecture as the build host and Python 3.11 or newer.

```sh
runner=experiments/network/workers.py
tag=network-study-01
build=build/network-eval
python3 "$runner" --host worker-1 worker-2 --tag "$tag" stage \
  --binary "$build/tet_network_eval" --packages "$build/packages"

# Launch each shard in a separate terminal, or background both and wait.
python3 "$runner" --host worker-1 --tag "$tag" run --shard-index 0 \
  --jobs 16 --config propagation ttl scale traffic
python3 "$runner" --host worker-2 --tag "$tag" run --shard-index 1 \
  --jobs 16 --config propagation ttl scale traffic
```

The two shards take alternating case/seed jobs. For pilot runs on a single worker, use a separate tag, `--shards 1 --shard-index 0 --seeds 101` and an optional `--case` selector. The runner retains failed cases and their logs. Check each return status before analysis. Worker data lives in `/tmp/tet-network-TAG` until collected. Use fresh archive filenames so earlier results are retained.

```sh
python3 "$runner" --host worker-1 --tag "$tag" fetch --archive /tmp/worker-1-results.tar.gz
python3 "$runner" --host worker-2 --tag "$tag" fetch --archive /tmp/worker-2-results.tar.gz
```

Each archive includes `raw/CASE/SEED` and the deployment hashes. Extract the two file trees into a common run root after verifying the case/seed directories are disjoint and the two manifests match.

For the recorded two-worker campaign, the following commands collect locally complete cases while a campaign is running and verify the full set after it finishes. Running the collector again safely fills missing trials. The build, SSH route and transfer manifests are shared by both shards.

```sh
python3 -B experiments/network/collect_workers.py --host worker-1 worker-2 --tag "$tag" \
  --out experiments/network/raw/production --config propagation ttl scale traffic
python3 -B experiments/network/analysis/verify_runs.py
```

In the recorded campaign both Debian 13 workers ran the identical native executable and shared objects. Each worker exposed 64 logical CPUs. Each shard used 32 concurrent processes. The pilot `scale-10-heavy/3141` produced byte-identical application, radio, acquisition and window measurements locally and on worker-1. Absolute package paths in the run configurations identify the respective deployment. Production comprised 180 trials per host with 360 successful launches, covering 36 treatments and ten paired seeds. Per-run timings and artifact digests are recorded in [campaign_execution.csv](results/campaign_execution.csv), [campaign_execution.json](results/campaign_execution.json) and the deployment manifest (`raw/production/artifact-sha256.json`).
