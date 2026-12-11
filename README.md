# Tet

Outdoor games on small devices that talk by radio.

A game is written in TypeScript, tried in a simulator, and played by people who carry the devices around. The [documentation](docs/README.md) says how; [start with a game](docs/tutorial.md).

## Building

Needs Node.js 24 or newer, CMake and a C++20 compiler. From this folder, first what the rest is built with:

```sh
npm install --prefix ts
npm run build --prefix ts
```

Then Studio, where games are made; this also needs [Emscripten](https://emscripten.org/):

```sh
npm install --prefix studio
npm --prefix studio run build:wasm
npm --prefix studio run build:deployment
npm --prefix studio run dev
```

Or the tests:

```sh
cmake -S test -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j3
ctest --test-dir build --output-on-failure
npm test --prefix ts
```

More is in [development](docs/development.md): the folders, the tests, the firmware.

## The parts

- [`ts/`](ts): the game language and its compiler
- [`include/`](include): the runtime
- [`devices/`](devices/README.md): the firmwares
- [`studio/`](studio/README.md): the editor, with a [`simulator/`](simulator/README.md)
- [`tooling/`](tooling/README.md): the `tet` command
- [`admin/`](admin/README.md): the organizer's page

## Bricks

Tet builds with components of [bricks](https://github.com/haberturdeur/bricks): Chronicler, Disnet, Events, MFRC522, mJaculus, Schwi and
Utility. [`bricks.commit`](bricks.commit) says which commit of it. Everything fetches that
commit by itself:

- host builds and the simulator through CMake's FetchContent ([`cmake/bricks.cmake`](cmake/bricks.cmake));
- firmwares through the component manager, each from its `main/idf_component.yml`;
- Studio, which needs Schwi's browser sources, into `.bricks/`.

To move to another commit, which must be pushed, run

```sh
scripts/bricks.py pin <commit>
```

and then `idf.py reconfigure` in each of `devices/`, which brings its lock up to date. The
commit is then in `bricks.commit`, the manifests and the locks; the `bricks_commit` test fails
when they differ. The namespaces (`bricks::tet`) and include
paths (`<bricks/tet/...>`) are from when Tet lived in bricks.

**With a checkout of bricks**, to try a change to a component before it is pushed, set

```sh
export BRICKS_DIR=~/bricks
```

before configuring a build. Host builds take it as `-DBRICKS_DIR=` too. It may be
at any commit. A configured build directory keeps the one it was configured with, and a firmware's
build rewrites its `dependencies.lock`, which is not to be committed then.
