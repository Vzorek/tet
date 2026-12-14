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
- Emscripten 7.0.5 (the version CI uses), for Studio and the pages that need no service
- ESP-IDF 6.1, for firmware, with `idf-component-manager` 3.1.3 or newer (`pip install -U "idf-component-manager>=3.1.3"` in
  its environment): bricks' components name each other by path in their git checkout, which older managers refuse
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

Builds `build/tet.tgz`, which `npm install -g build/tet.tgz` installs. `--again` takes the packages and WebAssembly of the last time. Each [release](#releasing) on GitHub holds the file under this name, `tet.tgz`, which README.md and SETUP.md install from `releases/latest`. The [manual](README.md) is in it, and Tet's `LICENSE` and the [notices](#licences) of what it carries built in.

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

A run by hand publishes only from a branch that the `github-pages` environment lets deploy, `main` today; for any other, the
Action's first job refuses before anything is built (`scripts/firmware.py check`).

`index.json` lists, newest first, one entry per device type and commit: the device, its name and chip, flash settings, the parts
with their offsets, sizes and SHA-256, the commit, branch, version, bricks commit and date. The newest 20 commits of `main` stay,
and the newest of every other branch. [flasher.md](flasher.md) has the format, the reasons for Pages, and how to publish from this
computer. A new device folder needs its `device.json` ([devices/README.md](../devices/README.md)), nothing else.

## Releasing

A version tag `v<version>` makes a release: the Action `.github/workflows/firmware.yml` tests it, publishes its firmware with the
flasher, the app and the admin page on GitHub Pages, and then makes a GitHub Release with `tet.tgz`.

Once, in the repository's settings: Settings, Environments, `github-pages`, Deployment branches and tags: add a rule for tags, `v*`.
Without it GitHub refuses a tag's deploy; the Action's first job checks this, and fails before anything is published.

Each release:

1. Set the version in both places, `devices/VERSION` and `version` in `tooling/package.json` (and `tooling/package-lock.json`),
   and commit.
2. Run [all tests](#all-tests) on that commit with `--browser`, on a machine where Playwright and Chromium launch, so that
   the browser tests run too.
3. Push it to `main`, so that the tag is on a branch of GitHub.
4. Tag it and push the tag:

   ```sh
   git tag -a v0.1.0 -m "Tet 0.1.0"
   git push origin v0.1.0
   ```

5. Watch the run (`gh run watch`). When it is done, check that `https://github.com/Vzorek/tet/releases/latest/download/tet.tgz`
   downloads and that the flasher offers the release.

What the tag's run does, job by job:

1. **`check`**: `scripts/firmware.py check` refuses a tag that is not `v` + `devices/VERSION`, or whose version
   `tooling/package.json` does not have, and a ref that the `github-pages` environment would not let deploy.
2. **`test`**, after it: `node scripts/package.mjs`, which builds `tet.tgz`; then the compiler's tests with these pages' links
   (`npm test --prefix ts`), Studio's (`npm --prefix studio test`), `tet`'s (`npm --prefix tooling test`) and
   `scripts/firmware_test.py`. Those that need a browser, a board or ESP-IDF's build of every firmware are not among them, nor the
   runtime's `ctest`: they run in [all tests](#all-tests), step 2.
3. **`build`**, beside them: every firmware, in ESP-IDF's container ([firmware](#firmware)). `scripts/firmware.py build`
   checks the tag's version again, as each image says it.
4. **`publish`**, once `check`, `test` and `build` passed: the firmware into the `firmware` branch, with the pages.
5. **`deploy`**: that branch to GitHub Pages.
6. **`release`**, once `deploy` passed: `gh release create` with `tet.tgz`, a full release, neither a draft nor a pre-release,
   as `releases/latest` skips those. Run again, it replaces the file of the release that is there.

If a job before `publish` fails, nothing is published: fix it in a new commit, and release that as the next version
(`v0.1.1`), rather than moving a tag that is public. If `deploy` fails after `publish`, the `firmware` branch has the release
but Pages does not serve it yet, and no GitHub Release is made. Mend the cause (such as the environment's rule), then re-run
the failed jobs of that run (`gh run rerun <run> --failed`): that deploys the tip of the branch and makes the release, with the
`tet.tgz` the run kept (30 days). Later than that, deploy with `gh workflow run firmware.yml -f deploy_only=true` (from `main`),
then build `tet.tgz` from the tag (`node scripts/package.mjs`) and make the release by hand:
`gh release create v0.1.0 build/tet.tgz --verify-tag --latest`.

## Licences

Tet is under the GNU General Public License, version 3 only: [LICENSE](../LICENSE). What is published carries the notices
of the third-party software built into it:

- **`tet.tgz`**: `LICENSE` and `THIRD-PARTY-NOTICES.txt`, which `tooling/scripts/assemble.mjs` copies into the package: Studio's
  notices. Its npm dependencies come with their own licences when npm installs them.
- **The app**, and Studio in `tet.tgz`: `THIRD-PARTY-NOTICES.txt` beside its `index.html`, which `studio/scripts/notices.mjs`
  writes after `vite build` with `scripts/notices.mjs`: every npm package Studio is built from, as `package-lock.json` lists it
  for production, and what its WebAssembly is built from, the sources CMake fetched into its build directory (bricks,
  mQuickJS), each with the licence files it carries. Packages without one of their own get theirs from `scripts/notices/`
  (VS Code, monaco-vscode-api, the codicons font).
- **The firmware**: each build's notices, a file beside its parts that `index.json` names (`notices`) and the flasher links to.
  `scripts/firmware.py` writes them as it builds: every component of the device's `dependencies.lock` with the licence files
  of its download in `managed_components/`, the sources CMake fetched (mQuickJS), ESP-IDF with its list of the software it
  carries, and the licence files in the device's folder: the `rg_box`'s fonts
  ([their licences](../devices/rg_box/main/ui/fonts/LICENSES.md)) and sounds
  ([their origin](../devices/rg_box/audio/SOURCE.md)). bricks' components have no licence file of their own; theirs is in
  `scripts/notices/bricks.txt`.
- **The flasher's page**: `licenses.txt`, of esptool-js and what it bundles.

## Bricks

Tet uses components of [bricks](https://github.com/haberturdeur/bricks), at the commit in `bricks.commit`. Builds fetch it by themselves.

- **To move to another commit**: `scripts/bricks.py pin <commit>`. It writes the commit into `bricks.commit` and every
  manifest. Where ESP-IDF's environment is (`idf.py` on `PATH`) and `BRICKS_DIR` is not set, it then relocks: each
  `devices/*/dependencies.lock` is written anew by the component manager. Elsewhere, run `scripts/bricks.py relock` on a
  machine with ESP-IDF, on a copy of the repository, and bring back the locks: they are the only files it changes.
  `ctest`'s `bricks_commit` (`scripts/bricks.py check`) fails until every manifest and lock names the commit.
- **Why relock, and not `idf.py reconfigure`**: beside the old lock, or the components it fetched into
  `managed_components/`, a reconfigure kept the old commit although the manifest named the new one, and the firmware
  built with the old bricks. `relock` removes both first, configures in a temporary build folder, and keeps the old lock
  if the component manager fails or the new lock names another commit. Which of the two held the old commit was not
  found out.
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
scripts/test-all.sh [--keep] [--browser] [--name <name>] [--cpus 0-47]
```

Builds and runs all of the above at once, as a change is tested before it is merged: the runtime's `ctest`, the compiler's
tests in six shards, these pages' links, Studio, `tet`, the admin (native and WebAssembly), the flasher's script, and
every firmware in `devices/`. It builds what the tests need first, by itself: the packages of `npm ci`, Studio's engine
and page, `tooling/dist`, the C++ tests. It needs what [Needs](#needs) lists but Java, with Emscripten and ESP-IDF in its
environment (or `IDF_PATH` set).

The browser tests run when Playwright and Chromium can be launched (`PLAYWRIGHT_MODULE`, `CHROMIUM_PATH`): Studio's
(`test:simulator` and its pages), `tet`'s (`tooling/test/browser.mjs` and `admin-browser.mjs`), the admin's (`offline.py`,
`root_service.py --browser`, `admin/test/browser.mjs`) and the flasher's page. Without a browser the rest of those suites
runs, and each of them shows as `partial (no browser)`, which does not fail the run. With `--browser`, or
`TET_REQUIRE_BROWSER=1`, a missing browser is an error: it stops before building anything.

It stays on the cores given, 48 by default: 16 for the C++ tests, 8 for the compiler's tests and Studio's engine, 20 for
the firmwares, 4 each and a sixth on the first's, 4 for the rest; with fewer, all share them. The builds go to `$TET_TEST_ROOT/<name>`
(`/tmp/$USER-tet/<branch>` by default), each suite's output to `logs/<suite>.log` there. At the end it prints each suite
with its result (`passed`, `partial (no browser)`, `failed`, or `blocked`) and time, and the wall time, deletes the builds
unless `--keep`, and fails if a suite failed or could not run because one it needs failed.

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
