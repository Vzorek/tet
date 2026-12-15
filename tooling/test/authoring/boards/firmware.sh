#!/usr/bin/env bash
# All that the run on boards needs, of one commit, made on another computer and brought back (devices/README.md#from-the-browser):
# `firmware`, the bench builds that it flashes; `page`, the admin page without a service that its part `offline` opens; `package`,
# the `tet` it installs; `simulated`, the boards of its dry run.
#
#     firmware.sh <out> [firmware] [page] [package] [simulated]        all, unless told which
#
# The code is the last commit of this repository's checkout, nothing uncommitted. <out>/firmware/<type> is the build folder
# of each device type with only what a flash needs, <out>/page the page, <out>/package/tet.tgz, <out>/simulated/tet_boards.mjs. A
# COMMIT beside each says of which it is. From the environment:
#
#     TET_BUILD_SSH     how to reach the computer, as "ssh -J user@gate user@computer"; without it, everything is built here
#     TET_BUILD_DIR     a folder there of its own, deleted at the end (/tmp/tet-boards)
#     TET_BUILD_ENV     a script there that puts ESP-IDF and Emscripten on PATH, if a shell there lacks them
#     TET_BUILD_CORES   as many cores as it may use there (16)
#     TET_BUILD_USB     the types whose console is to be at the chip's own USB, of those with a usb-console.defaults (none)
set -euo pipefail

out=$(realpath -m "${1:?where to put what is built}"); shift
what=${*:-firmware page package simulated}
repo=$(git -C "$(dirname "$0")" rev-parse --show-toplevel)
commit=$(git -C "$repo" rev-parse HEAD)
dir=${TET_BUILD_DIR:-/tmp/tet-boards} cores=${TET_BUILD_CORES:-16}
types="semaphore s3-root rg_box logic-v2.0 logic-v2.1 robodeck"
there() { if [ -n "${TET_BUILD_SSH:-}" ]; then $TET_BUILD_SSH "$(printf '%q ' bash -c "$1")"; else bash -c "$1"; fi; }

[ -z "$(git -C "$repo" status --porcelain --untracked-files=no)" ] || echo "Uncommitted changes are left out: $commit is built." >&2
mkdir -p "$out"

# The code, by git itself: the builds take their version from it.
git -C "$repo" bundle create "$out/tet.bundle" HEAD
there "rm -rf '$dir' && mkdir -p '$dir' && cat > '$dir/tet.bundle' && git init -q -b main '$dir/tet' && git -C '$dir/tet' fetch -q ../tet.bundle HEAD && git -C '$dir/tet' checkout -q FETCH_HEAD" < "$out/tet.bundle"
rm "$out/tet.bundle"
trap 'there "rm -rf \"$dir\"" < /dev/null' EXIT

prepare="set -euo pipefail; ${TET_BUILD_ENV:+source '$TET_BUILD_ENV' > /dev/null;} cd '$dir/tet'; cores=\"taskset -c 0-$((cores - 1)) nice\""

case " $what " in *" firmware "*)
    # One after another, each on all the cores: an ESP-IDF build cannot be told how many it may use but by its affinity.
    there "$prepare
for type in $types; do
    more=()
    case ' ${TET_BUILD_USB:-} ' in *\" \$type \"*) more=(\"-DSDKCONFIG_DEFAULTS=\$PWD/devices/\$type/sdkconfig.defaults;\$PWD/devices/common/bench.defaults;\$PWD/devices/\$type/usb-console.defaults\") ;; esac
    \$cores idf.py -C devices/\$type -B '$dir/build/'\$type -DTET_BENCH=ON \"\${more[@]}\" build > '$dir/'\$type.log 2>&1 || { tail -40 '$dir/'\$type.log; exit 1; }
    grep -q '^CONFIG_ESP_PHY_MAX_WIFI_TX_POWER=10\$' '$dir/build/'\$type/sdkconfig || { echo \"\$type is not at the power of the bench\"; exit 1; }
    grep -h 'smallest app partition' '$dir/'\$type.log || true
    mkdir -p '$dir/out/'\$type
    (cd '$dir/build/'\$type && cp --parents sdkconfig flasher_args.json \$(python3 -c 'import json; print(*json.load(open(\"flasher_args.json\"))[\"flash_files\"].values())') *.elf '$dir/out/'\$type)
done
cd '$dir/out' && find . -type f ! -name SHA256SUMS -print0 | sort -z | xargs -0 sha256sum > SHA256SUMS" < /dev/null
    mkdir -p "$out/firmware"
    there "tar -C '$dir/out' -cz ." < /dev/null | tar -C "$out/firmware" -xz
    (cd "$out/firmware" && sha256sum --quiet -c SHA256SUMS)
    echo "$commit" > "$out/firmware/COMMIT"
    ;;
esac

case " $what " in *" page "*)
    there "$prepare
emcmake cmake -S admin -B '$dir/build/page' -DCMAKE_BUILD_TYPE=Release > '$dir/page.log' 2>&1 && \$cores cmake --build '$dir/build/page' --target admin-static -j $cores >> '$dir/page.log' 2>&1 || { tail -40 '$dir/page.log'; exit 1; }" < /dev/null
    mkdir -p "$out/page"
    there "tar -C '$dir/build/page/static' -cz ." < /dev/null | tar -C "$out/page" -xz
    echo "$commit" > "$out/page/COMMIT"
    ;;
esac

case " $what " in *" package "*)
    there "$prepare
\$cores node scripts/package.mjs > '$dir/package.log' 2>&1 || { tail -40 '$dir/package.log'; exit 1; }" < /dev/null
    mkdir -p "$out/package"
    there "cat '$dir/tet/build/tet.tgz'" < /dev/null > "$out/package/tet.tgz"
    gzip -t "$out/package/tet.tgz"
    echo "$commit" > "$out/package/COMMIT"
    ;;
esac

case " $what " in *" simulated "*)
    there "$prepare
emcmake cmake -S tooling/test/authoring/boards/simulated -B '$dir/build/simulated' -DCMAKE_BUILD_TYPE=Release > '$dir/simulated.log' 2>&1 && \$cores cmake --build '$dir/build/simulated' --target tet_boards -j $cores >> '$dir/simulated.log' 2>&1 || { tail -40 '$dir/simulated.log'; exit 1; }" < /dev/null
    mkdir -p "$out/simulated"
    there "tar -C '$dir/build/simulated' -cz tet_boards.mjs tet_boards.wasm" < /dev/null | tar -C "$out/simulated" -xz
    echo "$commit" > "$out/simulated/COMMIT"
    ;;
esac

echo "Built of $commit in $out: $what"
