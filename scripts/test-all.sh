#!/usr/bin/env bash
# Builds and tests all of Tet at once, each suite beside the others (docs/development.md#all-tests):
#
#     scripts/test-all.sh [--keep] [--browser] [--name <name>] [--cpus <first>-<last>]
#
# Needs Node.js, CMake, Ninja, Python 3, Emscripten (emcmake on PATH) and ESP-IDF (idf.py on PATH, or IDF_PATH). Builds in
# $TET_TEST_ROOT/<name> (/tmp/$USER-tet/<branch> by default), on the cores given (0-47), and deletes the builds at the end
# unless --keep; the logs stay in <name>/logs. Prints a table of suites, results and times; exits 1 if any failed. Without
# a browser, the suites with browser tests run the rest and show as "partial (no browser)"; with --browser (or
# TET_REQUIRE_BROWSER=1), it refuses to start instead.
set -u

repo=$(cd "$(dirname "$0")/.." && pwd)
name=$(git -C "$repo" rev-parse --abbrev-ref HEAD 2>/dev/null || echo tet)
keep=0
require_browser=${TET_REQUIRE_BROWSER:-0}
cpus=${TET_CPUS:-0-47}

while [ $# -gt 0 ]; do
    case $1 in
    --keep) keep=1 ;;
    --browser) require_browser=1 ;;
    --name) name=$2; shift ;;
    --cpus) cpus=$2; shift ;;
    *) echo "usage: $0 [--keep] [--browser] [--name <name>] [--cpus <first>-<last>]" >&2; exit 2 ;;
    esac
    shift
done

name=${name//\//-}
work=${TET_TEST_ROOT:-/tmp/$USER-tet}/$name
logs=$work/logs
rm -rf "$work/state" "$logs" "$work/results"
mkdir -p "$work/state" "$logs"
began=$(date +%s)

# The cores, split among the suites that build at once: C++ 16, the compiler's tests and the engine 8, the firmwares 20,
# 4 each and a sixth on the first's, the rest 4. With fewer than 48, every suite shares them all.
first=${cpus%-*}
last=${cpus#*-}
part() {
    if [ $((last - first + 1)) -ge 48 ]; then echo "$((first + $1))-$((first + $1 + $2 - 1))"; else echo "$cpus"; fi
}
cpp_cores=$(part 0 16)
ts_cores=$(part 16 8)
rest_cores=$(part 44 4)

if ! command -v idf.py >/dev/null && [ -n "${IDF_PATH:-}" ]; then
    . "$IDF_PATH/export.sh" >/dev/null 2>&1
fi

# Whether a browser can be driven: the browser tests need Playwright (PLAYWRIGHT_MODULE) and Chromium (CHROMIUM_PATH).
browser=0
if (cd "$repo" && node -e "import(process.env.PLAYWRIGHT_MODULE || 'playwright').then(({chromium}) =>
        chromium.launch({headless: true, executablePath: process.env.CHROMIUM_PATH}).then(b => b.close()))") >/dev/null 2>&1; then
    browser=1
fi

if [ $browser -eq 0 ] && [ "$require_browser" = 1 ]; then
    echo "no browser: --browser needs Playwright (PLAYWRIGHT_MODULE) and Chromium (CHROMIUM_PATH) that launch" >&2
    exit 1
fi

# Runs suite $1 on cores $2 once the suites after `--` passed; its output goes to logs/$1.log.
suite() {
    local suite=$1 cores=$2 status start
    shift 2
    local needs=()
    while [ $# -gt 0 ] && [ "$1" != -- ]; do needs+=("$1"); shift; done
    shift

    for need in "${needs[@]}"; do
        while [ ! -e "$work/state/$need" ]; do sleep 2; done

        if [ "$(cat "$work/state/$need")" != passed ]; then
            echo "blocked by $need" >"$logs/$suite.log"
            echo "$suite blocked 0" >>"$work/results"
            echo blocked >"$work/state/$suite"
            return
        fi
    done

    start=$(date +%s)
    (cd "$repo" && TET_SUITE=$suite taskset -c "$cores" nice bash -c '"$@"' "$suite" "$@") >"$logs/$suite.log" 2>&1
    status=$?
    local result=passed
    [ $status -eq 0 ] || result=failed
    # A suite that passed without its browser tests is partial; the suites after it take it as passed.
    [ $status -eq 0 ] && [ -e "$work/state/$suite.no-browser" ] && result=partial
    echo "$suite $result $(($(date +%s) - start))" >>"$work/results"
    echo "${result/partial/passed}" >"$work/state/$suite"
}

# Says that the running suite leaves out its browser tests, $1 what they are: it shows as partial.
no_browser() {
    echo "$1 skipped: no browser"
    touch "$work/state/$TET_SUITE.no-browser"
}

# Starts Studio's built page on a free port, runs the command with STUDIO_URL, and stops it.
with_studio() {
    local port
    port=$(node -e "const s=require('net').createServer().listen(0,'127.0.0.1',()=>{console.log(s.address().port);s.close()})")
    (cd studio && exec node node_modules/vite/bin/vite.js preview --host 127.0.0.1 --port "$port" --strictPort) >/dev/null 2>&1 &
    local server=$!
    for _ in $(seq 100); do curl -sf "http://127.0.0.1:$port/" >/dev/null && break; sleep 0.2; done
    STUDIO_URL="http://127.0.0.1:$port/" "$@"
    local status=$?
    kill $server 2>/dev/null
    return $status
}

# Each suite, as a shell function run with the repository as working directory.
install_ts() { npm ci --prefix ts --no-audit --no-fund && npm run compile --prefix ts; }
install_studio() { npm ci --prefix studio --no-audit --no-fund; }
install_tooling() { npm ci --prefix tooling --no-audit --no-fund; }

# Studio: the engine (the simulator as WebAssembly), which the compiler's tests also use, the root's core, and the page.
build_studio() {
    STUDIO_WASM_BUILD=$work/studio-wasm BUILD_JOBS=8 node studio/scripts/build-wasm.mjs &&
        node studio/scripts/build-deployment.mjs &&
        STUDIO_WASM_BUILD=$work/studio-wasm npm --prefix studio run build
}
build_tooling() { STUDIO_WASM_BUILD=$work/studio-wasm npm --prefix tooling run prepare:assets; }

build_cpp() {
    cmake -S test -B "$work/cpp" -G Ninja -DCMAKE_BUILD_TYPE=Debug && cmake --build "$work/cpp" -j16
}
test_cpp() { ctest --test-dir "$work/cpp" -j16 --output-on-failure; }

# The compiler's tests in six shards at once, each in a process of its own; the pages' links are a suite of their own.
test_ts() {
    local files status=0 pids=()
    files=$(cd ts && ls dist/test/*.test.js | grep -v '/docs\.test\.js$')

    for i in 1 2 3 4 5 6; do
        # shellcheck disable=SC2086
        (cd ts && node --test --test-isolation=none --test-shard=$i/6 $files) >"$logs/ts-$i.log" 2>&1 &
        pids+=($!)
    done

    for pid in "${pids[@]}"; do wait "$pid" || status=1; done
    grep -h -E '^(ℹ (tests|pass|fail)|✖)' "$logs"/ts-*.log
    return $status
}
test_docs() { node --test ts/dist/test/docs.test.js; }

test_studio() {
    npm --prefix studio test || return 1
    [ $browser -eq 1 ] || { no_browser "browser tests"; return 0; }
    npm --prefix studio run test:simulator || return 1

    for test in browser explorer examples menu projects scenario deployment-browser runtime-problems definition-diagnostics editor-imports; do
        with_studio npm --prefix studio run "test:$test" || return 1
    done
}
test_tooling() {
    npm --prefix tooling test || return 1
    [ $browser -eq 1 ] || { no_browser "browser tests"; return 0; }
    node tooling/test/browser.mjs && node tooling/test/admin-browser.mjs
}

# Starts the admin's service $1 with the pages $2 on a new workspace and a free port, runs the rest with ADMIN_URL, and
# stops it.
with_admin() {
    local service=$1 web=$2 port workspace
    shift 2
    port=$(node -e "const s=require('net').createServer().listen(0,'127.0.0.1',()=>{console.log(s.address().port);s.close()})")
    workspace=$(mktemp -d)
    "$service" "$workspace" "$web" "$port" >/dev/null 2>&1 &
    local server=$!
    for _ in $(seq 100); do curl -sf "http://127.0.0.1:$port/" >/dev/null && break; sleep 0.2; done
    ADMIN_URL="http://127.0.0.1:$port" "$@"
    local status=$?
    kill $server 2>/dev/null
    rm -rf "$workspace"
    return $status
}

# The admin: its service and host tests, the proxy against a simulated root, and the pages built as WebAssembly; with a
# browser, both pages on a service of their own.
test_admin() {
    local native=$work/admin-native wasm=$work/admin-wasm
    cmake -S admin -B "$native" -G Ninja && cmake --build "$native" -j4 &&
        ctest --test-dir "$native" -j4 --output-on-failure || return 1
    emcmake cmake -S admin -B "$wasm" -G Ninja && cmake --build "$wasm" -j4 || return 1
    node admin/test/wasm-store.mjs "$wasm/web" && node admin/test/live-page.mjs && node admin/test/page-texts.mjs && node admin/test/setups.mjs && node admin/test/bundle.mjs &&
        node admin/test/usb.mjs "$wasm/static" || return 1

    if [ $browser -eq 1 ]; then
        python3 admin/test/offline.py "$wasm/static" &&
            python3 admin/test/root_service.py "$native/admin-service" "$wasm/web" --browser &&
            with_admin "$native/admin-service" "$wasm/web" node admin/test/browser.mjs
    else
        no_browser "browser tests"
        python3 admin/test/root_service.py "$native/admin-service" "$wasm/web"
    fi
}

# The flasher: scripts/firmware.py without ESP-IDF, and with a browser its page on a site of these firmwares, with the app
# from this Studio build.
test_flasher() {
    python3 scripts/firmware_test.py || return 1
    [ $browser -eq 1 ] || { no_browser "page test"; return 0; }
    python3 scripts/firmware.py --builds "$work/flasher-builds" -j4 build "$work/flasher-stage" --dirty &&
        python3 scripts/firmware.py site "$work/flasher-site" "$work/flasher-stage" --bench --studio studio/dist &&
        node flasher/test/page.mjs "$work/flasher-site"
}

# One firmware, for games, from its defaults (as scripts/firmware.py builds it), without BRICKS_DIR. Configured one at a
# time: the component manager fetches bricks into one cache for all, which does not take two at once.
build_firmware() {
    local device=$1 directory=$work/firmware-$1
    command -v idf.py >/dev/null || { echo "no ESP-IDF: idf.py is not on PATH and IDF_PATH is not set"; return 1; }
    mkdir -p "$directory" && rm -f "$directory/sdkconfig"
    local idf=(env -u BRICKS_DIR idf.py -C "devices/$device" -B "$directory" -DSDKCONFIG="$directory/sdkconfig")
    flock "$work/firmware.lock" "${idf[@]}" reconfigure && "${idf[@]}" build
}

export work logs browser
export -f no_browser with_studio with_admin install_ts install_studio install_tooling build_studio build_tooling build_cpp test_cpp \
    test_ts test_docs test_studio test_tooling test_admin test_flasher build_firmware

suite install-ts "$rest_cores" -- install_ts &
suite install-studio "$rest_cores" -- install_studio &
suite install-tooling "$rest_cores" -- install_tooling &
suite studio-build "$ts_cores" install-studio -- build_studio &
suite tooling-build "$rest_cores" studio-build install-tooling -- build_tooling &
suite cpp-build "$cpp_cores" install-ts -- build_cpp &
suite cpp "$cpp_cores" cpp-build -- test_cpp &
# After the C++ build, which compiles the compiler again into the same folder.
suite ts "$ts_cores" cpp-build studio-build tooling-build -- test_ts &
suite docs "$rest_cores" cpp-build -- test_docs &
suite studio "$rest_cores" studio-build -- test_studio &
suite tooling "$rest_cores" tooling-build -- test_tooling &
suite admin "$rest_cores" -- test_admin &
suite flasher "$rest_cores" studio-build -- test_flasher &

offset=24
for folder in "$repo"/devices/*/device.json; do
    device=$(basename "$(dirname "$folder")")
    suite "firmware-$device" "$(part $offset 4)" -- build_firmware "$device" &
    offset=$((offset + 4))
    [ $offset -lt 44 ] || offset=24
done

wait

printf '\n%-24s %-21s %8s\n' suite result seconds
sort "$work/results" | while read -r suite result seconds; do
    [ "$result" = partial ] && result="partial (no browser)"
    printf '%-24s %-21s %8s\n' "$suite" "$result" "$seconds"
done
printf '%-24s %-21s %8s\n' "(wall time)" "" "$(($(date +%s) - began))"
echo "logs: $logs"

if [ $keep -eq 0 ]; then
    find "$work" -mindepth 1 -maxdepth 1 ! -name logs ! -name results -exec rm -rf {} +
fi

! grep -q -E ' (failed|blocked) ' "$work/results"
