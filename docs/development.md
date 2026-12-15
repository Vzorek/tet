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
2. Run [all tests](#all-tests) on that commit. The tag's run does the [browser tests](#browser-tests) itself, and publishes nothing
   without them; running them before, with `--browser` where Playwright, Chromium and Firefox launch, saves a version number if one fails.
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
   `scripts/firmware_test.py`. The runtime's `ctest` and the admin's are not among them, nor those that need a board: the first two
   run in [all tests](#all-tests), step 2.
3. **`build`**, beside them: every firmware, in ESP-IDF's container ([firmware](#firmware)). `scripts/firmware.py build`
   checks the tag's version again, as each image says it.
4. **`browser`**, after `check` and `build`: all [browser tests](#browser-tests), with the Playwright, Chromium and Firefox that
   `scripts/browser/package-lock.json` pins, the flasher's page on the firmwares of `build`. A browser that is missing is an error. If
   a test fails, the run keeps its output and screenshots as `browser-failures-<attempt>`, 14 days (`gh run download <run>`).
5. **`publish`**, once `check`, `test`, `build` and `browser` passed: the firmware into the `firmware` branch, with the pages.
6. **`deploy`**: that branch to GitHub Pages.
7. **`release`**, once `deploy` passed: `gh release create` with `tet.tgz`, a full release, neither a draft nor a pre-release,
   as `releases/latest` skips those. Run again, it replaces the file of the release that is there.

If a job before `publish` fails, nothing is published. If it failed by chance, as a test in a browser may on a slow machine, re-run
the failed jobs of that run (`gh run rerun <run> --failed`), which then goes on to publish. Else fix it in a new commit, and
release that as the next version (`v0.1.1`), rather than moving a tag that is public. If `deploy` fails after `publish`, the `firmware` branch has the release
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
- **The compiler on random games**: `npm run test:pbt --prefix ts`, [below](#property-based-tests-of-the-compiler).
- **Studio**: [built](../studio/README.md) first, `npm --prefix studio test`.
- **`tet`**: [prepared](tet.md#install) as for `npm pack`, `npm --prefix tooling test`.
- **In a browser**: Studio's pages, those that `tet` serves, the admin's and the flasher's, [below](#browser-tests).
- **The admin**: [its README](../admin/README.md).
- **The flasher and `scripts/firmware.py`**: [the flasher's README](../flasher/README.md); `firmware_script` in `ctest` tests the script without ESP-IDF.
- **These pages**: `docs.test.ts`, of the compiler's tests, checks that links lead somewhere.

Most tests that end in `schwi_tests` play whole games on a simulated radio, Schwi. Their devices are the real runtime.

## Browser tests

```sh
npm ci --prefix scripts/browser                                                # Playwright, once
npx --prefix scripts/browser playwright install --only-shell chromium firefox  # and its browsers
node scripts/package.mjs                                                       # Studio and the tooling, after each change to what they carry
node scripts/browser-tests.mjs                                                 # all of them
node scripts/browser-tests.mjs admin tooling/admin-browser                     # a group, or one; --list names them
```

`scripts/browser-tests.mjs` runs every test that needs a browser and no board, by itself, in [all tests](#all-tests) and in the Action
that [releases](#releasing). Each suite is in its list once, so that one added there runs in all three. The groups:

- **`studio`**: Studio's pages and the simulated devices, on `studio/dist`.
- **`tooling`**: Studio and the admin page as `tet studio` serves them, on simulated boards. `admin-browser` plays on the real root on
  this computer, [lasting events](sessions.md#lasting-events) among it. `frames` is the pages that the app
  shows in frames: after **▶**, as the mode changes while they load, on real devices and in an agent session. `firefox` is the same in
  Firefox, which gives up loading a frame whose address is touched too early, where Chromium goes on; all other suites run in Chromium
  alone.
- **`admin`**: the admin page without a service, and on the admin's service with a simulated root.
- **`live`**: the admin's live view and conflicts on Tet's own root with simulated devices (`test/live_console_demo.cpp`).
- **`flasher`**: the flasher's page, with the admin page and the app beside it, on a site of real firmwares: those of `--stage`, else it
  builds them, which needs ESP-IDF.

It builds what `scripts/package.mjs` does not, in `build/browser` (`--builds`): the admin, which needs Emscripten, the demo, and the
flasher's site. Every server it starts takes a free port. All suites run, also after one that failed; at the end it prints each with its
result and time. What failed leaves its output and a screenshot of each page that was open (`scripts/browser/playwright.mjs`) in
`build/browser/failures` (`--failures`).

Without a browser it fails rather than leave anything out: a run that skipped them looks like one that passed. Playwright's exact
version is in `scripts/browser/package.json`, and each version of Playwright drives one build of Chromium and one of Firefox, so all are pinned there; to
move them, change it and run `npm install --prefix scripts/browser`. A Playwright has browsers only for the systems it knew when it was made, so the
Action's job runs on a named Ubuntu, 24.04, rather than on GitHub's latest, which moves by itself: 1.59.1 has none for 26.04. A newer Playwright may
let the job move to a newer Ubuntu. `PLAYWRIGHT_MODULE` (the path of a Playwright's `index.mjs`) and
`CHROMIUM_PATH` and `FIREFOX_PATH` take installed ones instead.

## Property-based tests of the compiler

`ts/test/pbt/` makes random games and checks what the [compiler](compiler.md) does with them, with
[fast-check](https://fast-check.dev/), which shrinks a game that fails to a small one and says the seed that finds it
again.

```sh
npm run test:pbt --prefix ts                                  # each property, 100 games
TET_PBT_RUNS=100000 TET_PBT_MINUTES=10 npm run test:pbt --prefix ts   # the long run: 10 minutes a property
TET_PBT_SEED=1234 npm run test:pbt --prefix ts -- differential # one property, again with the seed it printed
```

`TET_PBT_VERBOSE=1` prints each game's time and outcome, and `TET_PBT_CURRENT=<file>` writes each game to the file
before it runs, to catch one that never ends. `TET_PBT_SAVE=0` keeps failures out of the fixtures, and
`TET_PBT_KNOWN=1` also makes the mistakes of findings not fixed yet; `TET_PBT_FINDING=<name>` saves a failure with
that finding as `known`.

- **The games** (`generators.ts`): from one class and a few rules up to three classes, as plain data (`game-ir.ts`) that
  is written out as the TypeScript an author writes, a device adapter for each class and maybe a setup file, so that a
  build runs the whole pipeline, its types first. They have number fields of each group, Flags, Sums and `oneOf`s, params of each
  kind, buttons, inputs, timers and ticks, preconditions, `guards` and `match`, nested, arithmetic, and, beside those
  that the reference plays, the game's own rules, `keyed` and `Bounded` values, timeline events, requests, transactions with offer and
  answer, invariants, and devices linked by name, by colour or by hand.
- **The mistakes** (`mutations.ts`): one known mistake made in a valid game, such as a start value out of range, `&&`
  on two tests, a duplicate event, a timer under a second, `Math.random` in the definition, a setup value out of range,
  with the code the build must give there.
- **The properties** (`properties.ts`):
  - `never-inside`: the build never fails inside Tet, no exception and no `GAME1099`, on valid and on mistaken games;
  - `valid-clean`: a valid game builds without errors, and every message points at a line of the game's own files;
  - `deterministic`: a second build, in another time zone and environment, gives the same package and messages;
  - `mutation-reported`: a mistake gets its code at its place; `multi-error`: two or three mistakes of one
    [step](compiler.md#steps) each get theirs, in one build;
  - `differential`: the game plays on the devices' engine (`simulator/`), its buttons pressed at random, and each
    device's state after every press is what `reference.ts` says, a small interpreter of [rules](rules.md) for one
    device's rules on its own state;
  - `claims-sound`: what the build [tells of a condition](compiler.md#what-the-build-tells-of-rules), that it always
    or never holds, that an arm never runs (`GAME1033`, `GAME1020`) or a rule stops after so many times (`GAME1034`), is
    not contradicted by any state in the declared ranges that sampling finds, nor by the plays.
- **The engine**: `differential` and `claims-sound` need it built, as `TET_ENGINE` (Studio's `tet_simulator.js`, which
  `npm --prefix studio run build:wasm` makes); without it they are skipped.
- **A failure** is saved in `ts/test/fixtures/pbt/`, the shrunk game as it was found, with its property, seed and what
  failed. The compiler's tests replay each one (`compiler-pbt.test.ts`), beside each property with a few games of a
  fixed seed (`TET_PBT_SUITE_RUNS`, 3). A failure not fixed yet names its finding in `known`, and the tests list it as
  to do rather than fail; once it is fixed, remove `known`.

The generators make only games that build: a valid game that does not is a mistake of the compiler or of the generator,
and either is fixed where it is.

## All tests

```sh
scripts/test-all.sh [--keep] [--browser] [--name <name>] [--cpus 0-47]
```

Builds and runs all of the above at once, as a change is tested before it is merged: the runtime's `ctest`, the compiler's
tests in six shards, these pages' links, Studio, `tet`, the admin (native and WebAssembly) and its live view, the flasher's
script, and every firmware in `devices/`. It builds what the tests need first, by itself: the packages of `npm ci`, Studio's engine
and page, `tooling/dist`, the C++ tests. It needs what [Needs](#needs) lists but Java, with Emscripten and ESP-IDF in its
environment (or `IDF_PATH` set).

The [browser tests](#browser-tests) run when Playwright, Chromium and Firefox can be launched, each group in the suite of its part, and `live` as
a suite of its own after the C++ tests' build and the admin's. Without a browser the rest of those suites
runs, and each of them shows as `partial (no browser)`, which does not fail the run. With `--browser`, or
`TET_REQUIRE_BROWSER=1`, a missing browser is an error: it stops before building anything. The output and screenshots of browser
tests that failed are in `logs/browser`.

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
