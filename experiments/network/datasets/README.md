# Portable simulation data

`network-raw.tar.xz`, 92 MB, is kept outside the repository; `SHA256SUMS` here names the file that belongs in this folder. It holds the expanded `raw/` tree for experiments 1–4, including every production, pilot and validation run stored there. Each production trial retains its stdout, stderr, status, parameters and measurement CSVs. The archive also contains the isolated-link calibration inputs and raw outputs, the paired instrumentation checks and the acquisition diagnostics. The physical comparison has a separate `hardware/raw/` directory.

The records name the machines `worker-1`, `worker-2` and `workstation`, and paths are without accounts and home folders. Nothing else was changed after the runs, and no measurement table holds either.

From `experiments/network/`, verify the archive and its inventory.

```sh
(cd datasets && sha256sum --check SHA256SUMS)
```

Unpack into an empty directory, preserving relative paths, and compare the extracted contents with the saved per-file hashes.

```sh
dest=$(mktemp -d)
tar -xJf datasets/network-raw.tar.xz -C "$dest"
gzip -dc datasets/RAW-SHA256SUMS.gz | (cd "$dest" && sha256sum --quiet --check -)
```

To compare the original expanded measurements in this checkout, run the same check in the experiment directory.

```sh
gzip -dc datasets/RAW-SHA256SUMS.gz | sha256sum --quiet --check -
```

To regenerate the archive with GNU tar and xz, run `python3 datasets/pack.py`. The script normalizes archive timestamps and ownership, compares the full list and SHA-256 of archive members with the source files, and rechecks the input tree after writing. The analysis scripts consume the expanded CSVs. Their production input root is `raw/production/`.
