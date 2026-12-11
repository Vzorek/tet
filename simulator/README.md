# TET simulator engine

The engine runs real TET nodes with mJaculus/mQuickJS, Chronicler's host NOR flash
shim, Disnet Flood and Schwi. Behaviour and rationale live in the
[Studio feature doc](../../studio/docs/development-environment.md), and those of the simulated players in
[Tet's](../docs/simulator.md).

Build native checks:

```sh
cmake -S tet/simulator -B /tmp/tet-simulator-native
cmake --build /tmp/tet-simulator-native -j4
ctest --test-dir /tmp/tet-simulator-native --output-on-failure
```

Build the browser module with an activated Emscripten SDK:

```sh
emcmake cmake -S tet/simulator -B /tmp/tet-simulator-wasm -DCMAKE_BUILD_TYPE=Release
cmake --build /tmp/tet-simulator-wasm -j4
```

The outputs are `tet_simulator.js` (an ES module factory) and
`tet_simulator.wasm`. `FETCHCONTENT_SOURCE_DIR_MQUICKJS` can point at an existing
checkout of the pinned dependency for an offline build. Set `EM_CACHE` to a
writable directory when the SDK's cache is read-only.

Check the Wasm module against the native engine, including state, hardware
output, and the complete Schwi trace:

```sh
/tmp/tet-simulator-native/tet_simulator_tests \
  tet/test/fixtures/package-partial-golden.hex /tmp/tet-simulator-native.json
node tet/simulator/wasm_tests.mjs /tmp/tet-simulator-wasm/tet_simulator.js \
  /tmp/tet-simulator-native.json
```

Optional authored-package checks also exercise full-root archive files and the
Studio starter's control-only organizer:

```sh
node tet/ts/dist/analysis/game-build-cli.js \
  --project tet/ts/games/full-claims/tsconfig.json --out-dir /tmp/tet-full-claims
/tmp/tet-simulator-native/tet_simulator_tests \
  tet/test/fixtures/package-partial-golden.hex /tmp/tet-simulator-native.json \
  /tmp/tet-full-claims/package.bin /tmp/studio-starter.tet-game
node tet/simulator/integration_tests.mjs /tmp/tet-simulator-wasm/tet_simulator.js \
  /tmp/tet-full-claims/package.bin /tmp/studio-starter.tet-game
```

The starter package argument is optional; export it from Studio's unchanged
example project to run that check. The compiler command requires the TypeScript
compiler's existing build and dependencies under `tet/ts`.

Play Studio's [GhostBuster example](../docs/simulator-example.md), with its simulated players:

```sh
node tet/ts/dist/analysis/game-build-cli.js \
  --project tet/ts/games/ghostbuster/tsconfig.json --out-dir /tmp/tet-ghostbuster
node tet/simulator/example_tests.mjs /tmp/tet-simulator-wasm/tet_simulator.js /tmp/tet-ghostbuster
```

`npm --prefix studio run test:simulator` does this, and plays it in a browser.
