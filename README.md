# Tet

Outdoor games played on ESP32 devices.

TypeScript declares games; JavaScript executes runtime game logic and rendering;
C++ owns datatypes, state, replication and persistence. Start with the
[documentation](docs/README.md).

## Build and test

```sh
npm install --prefix ts
npm run build --prefix ts
cmake -S test -B /tmp/tet-full-build -DCMAKE_BUILD_TYPE=Debug
cmake --build /tmp/tet-full-build -j3
ctest --test-dir /tmp/tet-full-build --output-on-failure
npm test --prefix ts
```

CMake fetches pinned mQuickJS; offline builds can provide
`FETCHCONTENT_SOURCE_DIR_MQUICKJS`. `TET_BUILD_RUNTIME_TESTS=OFF` excludes JS
integration tests. See [test usage](test/README.md) and
[mJaculus usage](https://github.com/haberturdeur/bricks/blob/feat/components/mjaculus/README.md).

[Game builds](docs/game-build.md) lower TypeScript games into runtime packages.
[Runtime Bayou games](docs/bayou-runtime.md) documents the current JS
execution boundary and the full root's loaded classes. [Runtime sessions](docs/runtime.md)
connect `Node`/`Device` to cached JS and owner histories, and document remaining
partial root, publication and device-validation limits.

## Documentation

What each feature does and how it is used is in its component's `docs/` folder. Why, and the decisions behind it, is in
the tet-wiki repo.

| Component | What it is | Feature docs |
| --- | --- | --- |
| Tet | the game language, its build, and the runtime (`ts/`, `include/`, `devices/`, `simulator/`, `tooling/`) | [index](docs/README.md) |
| Admin | the organizer's page, its C++ core and its hosts | [index](admin/docs/README.md) |
| Studio | game development in a browser, with a simulator | [index](studio/docs/README.md) |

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
