#!/usr/bin/env bash
# Build the one ns-3-only executable and compile the actual flag-race package.
set -euo pipefail
exp_dir=$(cd "$(dirname "$0")" && pwd)
tet_dir=$(cd "$exp_dir/../.." && pwd)
build_dir=$(realpath -m "${BUILD_DIR:-$exp_dir/build}")
mkdir -p "$build_dir/ts" "$build_dir/packages/flag-race"
args=(-G Ninja -DCMAKE_BUILD_TYPE=Release)
if [[ -n ${BRICKS_DIR:-} ]]; then
    actual=$(git -C "$BRICKS_DIR" rev-parse HEAD)
    expected=$(cat "$tet_dir/bricks.commit")
    [[ $actual == "$expected" ]] || { echo "BRICKS_DIR is $actual; expected $expected" >&2; exit 1; }
    args+=("-DBRICKS_DIR=$BRICKS_DIR")
fi
if [[ -n ${MQUICKJS_DIR:-} ]]; then
    expected=7dbcb772e3370951dda120de9ce38a749b5ca6eb
    [[ $(git -C "$MQUICKJS_DIR" rev-parse HEAD) == "$expected" ]] || { echo "Wrong mQuickJS revision" >&2; exit 1; }
    args+=("-DFETCHCONTENT_SOURCE_DIR_MQUICKJS=$MQUICKJS_DIR")
fi
if [[ -n ${NS3_PREFIX:-} ]]; then
    args+=("-DCMAKE_PREFIX_PATH=$NS3_PREFIX")
fi
cmake -S "$exp_dir" -B "$build_dir" "${args[@]}" "-DTET_EVAL_DEPS_ONLY=${DEPS_ONLY:-OFF}"
cmake --build "$build_dir" --parallel "${JOBS:-2}"
# Use an isolated copy so that npm never changes the Tet checkout's installed modules.
rsync -a --exclude 'node_modules/' --exclude 'dist/' --exclude 'generated/' "$tet_dir/ts/" "$build_dir/ts/"
pushd "$build_dir/ts" >/dev/null
lock=$(sha256sum package-lock.json)
if [[ ! -f .installed-lock || ! -d node_modules || $(cat .installed-lock) != "$lock" ]]; then
    npm ci --prefer-offline --no-audit --no-fund
    echo "$lock" > .installed-lock
fi
printf '%s\n' '{"extends":"./tsconfig.json","include":["analysis/game-build-cli.ts"]}' > tsconfig.eval.json
./node_modules/.bin/tsc -p tsconfig.eval.json
node dist/analysis/game-build-cli.js --project games/flag-race/tsconfig.json --out-dir "$build_dir/packages/flag-race"
popd >/dev/null
