# TET simulator engine

The engine runs real TET nodes with mJaculus/mQuickJS, Chronicler's host NOR flash
shim, Disnet Flood and Schwi. How to use it, and its
simulated players, is in the [tutorial](../docs/tutorial.md).

Build native checks:

```sh
cmake -S simulator -B /tmp/tet-simulator-native
cmake --build /tmp/tet-simulator-native -j4
ctest --test-dir /tmp/tet-simulator-native --output-on-failure
```

Build the browser module with an activated Emscripten SDK:

```sh
emcmake cmake -S simulator -B /tmp/tet-simulator-wasm -DCMAKE_BUILD_TYPE=Release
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
  test/fixtures/package-partial-golden.hex /tmp/tet-simulator-native.json
node simulator/wasm_tests.mjs /tmp/tet-simulator-wasm/tet_simulator.js \
  /tmp/tet-simulator-native.json
```

Optional authored-package checks also exercise a game with a full root and the
Studio starter's control-only organizer:

```sh
node ts/dist/analysis/game-build-cli.js \
  --project ts/games/full-claims/tsconfig.json --out-dir /tmp/tet-full-claims
/tmp/tet-simulator-native/tet_simulator_tests \
  test/fixtures/package-partial-golden.hex /tmp/tet-simulator-native.json \
  /tmp/tet-full-claims/package.bin /tmp/studio-starter.tet
node simulator/integration_tests.mjs /tmp/tet-simulator-wasm/tet_simulator.js \
  /tmp/tet-full-claims/package.bin /tmp/studio-starter.tet
```

The starter package argument is optional; export it from Studio's unchanged
example project to run that check. The compiler command requires the TypeScript
compiler's existing build and dependencies under `ts`.

Play Studio's [GhostBuster example](../docs/tutorial.md), with its simulated players:

```sh
node ts/dist/analysis/game-build-cli.js \
  --project ts/games/ghostbuster/tsconfig.json --out-dir /tmp/tet-ghostbuster
node simulator/example_tests.mjs /tmp/tet-simulator-wasm/tet_simulator.js /tmp/tet-ghostbuster
```

Play the card games, whose simulated players hold cards to stations ([cards](../docs/cards.md#in-the-simulator)):

```sh
for game in card-trucks routing-game; do
  node ts/dist/analysis/game-build-cli.js --project ts/games/$game/tsconfig.json --out-dir /tmp/tet-$game
done
node simulator/card_tests.mjs /tmp/tet-simulator-wasm/tet_simulator.js /tmp/tet-card-trucks /tmp/tet-routing-game
```

`npm --prefix studio run test:simulator` does this, and plays the example in a browser.
