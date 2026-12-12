# Development

How to build and test Tet itself.

```sh
npm install --prefix ts
npm run build --prefix ts
cmake -S test -B build
cmake --build build -j3
ctest --test-dir build --output-on-failure
npm test --prefix ts
```

The first line comes first: with the compiler, CMake builds the games that the C++ tests play.

## Needs

- Node.js 24 or newer
- CMake, a C++20 compiler, and Python 3
- Emscripten, for Studio and the pages that need no service
- ESP-IDF 6.1, for firmware
- JDK 21 and the Android SDK, for the Android app
- Java and [PlantUML](https://plantuml.com/download), for the pictures in these pages

CMake fetches what else it needs: bricks, and mQuickJS, which runs JavaScript on devices.

## Where things are

- **`ts/`**: the compiler, and the example games in `ts/games`.
- **`include/`**: the runtime, in C++ headers.
- **`devices/`**: the [firmwares](devices.md).
- **`simulator/`**: the runtime on a simulated field, for Studio.
- **`studio/`**: the editor and simulator in a browser.
- **`tooling/`**: the [`tet`](tet.md) command.
- **`admin/`**: the [admin page](admin-internals.md) and its hosts.
- **`test/`**: the tests of the runtime.

## The `tet` command

```sh
node scripts/package.mjs
```

Builds `build/tet.tgz`, which `npm install -g build/tet.tgz` installs. `--again` takes the packages and WebAssembly of the last time. A release on GitHub holds the file under this name, `tet.tgz`. The [manual](README.md) is in it.

## Firmware

A plain `idf.py build` of a device is for games, at full radio power; the bench's builds add `-DTET_BENCH=ON`, for low power, in a
build directory of their own ([radio power](devices.md#radio-power)). `radio_power` in `ctest` checks the defaults and the bench
scripts' refusal of a build for games.

A push to GitHub that changes the firmware or the pages builds the firmware of every folder in `devices/`, at full radio power;
a version tag or a manual run also publishes it with the [flasher](flasher.md) and the admin page on GitHub Pages:
`https://tet.vzorek.com/` the flasher, `admin/` the admin page, the index at `firmware/index.json`. The Action
`.github/workflows/firmware.yml` runs `scripts/firmware.py`, which does all of it:

```sh
scripts/firmware.py build <stage>                 # every firmware: parts, photos, entries.json
scripts/firmware.py site <site> <stage>           # into a site: firmware/index.json, firmware/files/, both pages (needs emcmake)
gh workflow run firmware.yml --ref <branch>       # build and publish a branch by hand, on GitHub
```

`index.json` lists, newest first, one entry per device type and commit: the device, its name and chip, flash settings, the parts
with their offsets, sizes and SHA-256, the commit, branch, version, bricks commit and date. The newest 20 commits of `main` stay,
and the newest of every other branch. [flasher.md](flasher.md) has the format, the reasons for Pages, and how to publish from this
computer. A new device folder needs its `device.json` ([devices/README.md](../devices/README.md)), nothing else.

## Bricks

Tet uses components of [bricks](https://github.com/haberturdeur/bricks), at the commit in `bricks.commit`. Builds fetch it by themselves.

- **To move to another commit**: `scripts/bricks.py pin <commit>`, then `idf.py reconfigure` in each folder of `devices/`.
- **To try a change in bricks**: `export BRICKS_DIR=<checkout>` before configuring. Do not commit the `dependencies.lock` that a firmware's build then writes.

## Tests

- **The runtime**: `ctest`, as above. `-DTET_BUILD_RUNTIME_TESTS=OFF` leaves out those that need games. [`test/`](../test/README.md) says what most of them play.
- **The compiler**: `npm test --prefix ts`. It builds every game and compares the packages with `test/fixtures/game-build-hashes.txt`; `TET_UPDATE_BUILD_HASHES=1` before it rewrites the file.
- **One of them**: `npm run compile --prefix ts`, then `node --test ts/dist/test/<name>.test.js`.
- **Studio**: [built](../studio/README.md) first, `npm --prefix studio test`; those in a browser are `npm --prefix studio run test:<name>`.
- **`tet`**: [prepared](tet.md#install) as for `npm pack`, `npm --prefix tooling test`; in a browser, `npm --prefix tooling run test:browser` and `test:admin-browser`.
- **The admin**: [its README](../admin/README.md).
- **The flasher and `scripts/firmware.py`**: [the flasher's README](../flasher/README.md); `firmware_script` in `ctest` tests the script without ESP-IDF.
- **These pages**: `docs.test.ts`, of the compiler's tests, checks that links lead somewhere.

Most tests that end in `schwi_tests` play whole games on a simulated radio, Schwi. Their devices are the real runtime.

## All tests

```sh
scripts/test-all.sh [--keep] [--name <name>] [--cpus 0-47]
```

Builds and runs all of the above at once, as a change is tested before it is merged: the runtime's `ctest`, the compiler's
tests in six shards, these pages' links, Studio, `tet`, the admin (native and WebAssembly), the flasher's script, and
every firmware in `devices/`. It builds what the tests need first, by itself: the packages of `npm ci`, Studio's engine
and page, `tooling/dist`, the C++ tests. It needs what [Needs](#needs) lists but Java, with Emscripten and ESP-IDF in its
environment (or `IDF_PATH` set). The browser tests run when Playwright and Chromium can be found (`PLAYWRIGHT_MODULE`,
`CHROMIUM_PATH`); without them the rest runs and says so in the suites' logs.

It stays on the cores given, 48 by default: 16 for the C++ tests, 8 for the compiler's tests and Studio's engine, 20 for
the firmwares, 4 each and a sixth on the first's, 4 for the rest; with fewer, all share them. The builds go to `$TET_TEST_ROOT/<name>`
(`/tmp/$USER-tet/<branch>` by default), each suite's output to `logs/<suite>.log` there. At the end it prints each suite
with its result and time, and the wall time, deletes the builds unless `--keep`, and fails if a suite failed or could
not run because one it needs failed.

## Diagrams

```sh
PLANTUML_JAR=<plantuml.jar> scripts/diagrams.sh
```

Draws each `docs/diagrams/*.puml` to the SVG beside it, which the pages show. Commit both. `style.iuml` is the look of all.

## Changing a format

Nothing reads old formats: after a change, rebuild the games, and erase the devices. Bump the [format version](storage.md#format-version) in the same change, `format_version` in `include/bricks/tet/format.hpp` and `formatVersion` in `ts/analysis/format.ts`: by it devices refuse games, setups, notes, registers and journals of another version, and fetch no objects from a device of one. Byte-for-byte examples of packages are in `test/fixtures`.

The number of the firmware is in `devices/VERSION`.

## See

- [Architecture](architecture.md): how the parts work together.
- [Compiler](compiler.md), [Radio](radio.md), [Storage](storage.md): each in detail.
