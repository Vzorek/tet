#!/usr/bin/env bash
# Run inside an atomic three-C3 benchd lease with the ESP-IDF environment active.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
image=${1:?pass the built tet_mesh_probe.bin}
output=${2:?pass a fresh output directory}
ports=("${LAB_DUT_CONSOLE:?}" "${LAB_RELAY_CONSOLE:?}" "${LAB_ECHOER_CONSOLE:?}")
parent=$(mktemp -d)
backup="$parent/original-app"
mkdir -p "$output"
cleanup() {
  if [[ -d "$backup" ]]; then
    python "$here/flash.py" restore "$image" "$backup" "${ports[@]}" || return 1
    for i in 0 1 2; do
      rm -f -- "$backup/board$i.bin" "$backup/board$i.pt"
    done
    rmdir "$backup" "$parent"
  fi
}
trap cleanup EXIT
python "$here/flash.py" install "$image" "$backup" "${ports[@]}"
python "$here/run.py" --boards "${ports[@]}" --first 11 --last 11 --out "$output/pilot-c3"
python "$here/run.py" --boards "${ports[@]}" --out "$output/c3"
