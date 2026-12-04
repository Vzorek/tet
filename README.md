# TET distributed games

TypeScript declares games; JavaScript executes runtime game logic and rendering;
C++ owns datatypes, state, replication and persistence. Start with the
[feature documentation](docs/README.md) for implemented behavior, decisions and
unfinished integration.

## Build and test

```sh
npm install --prefix tet/ts
npm run build --prefix tet/ts
cmake -S tet/test -B /tmp/tet-full-build -DCMAKE_BUILD_TYPE=Debug
cmake --build /tmp/tet-full-build -j3
ctest --test-dir /tmp/tet-full-build --output-on-failure
npm test --prefix tet/ts
```

CMake fetches pinned mQuickJS; offline builds can provide
`FETCHCONTENT_SOURCE_DIR_MQUICKJS`. `TET_BUILD_RUNTIME_TESTS=OFF` excludes JS
integration tests. See [test usage](test/README.md) and
[mJaculus usage](../mjaculus/README.md).

[Game builds](docs/game-build.md) distinguish runtime packages from reference
backends. [Runtime Bayou games](docs/bayou-runtime.md) documents the current JS
execution boundary and the full root's loaded classes. [Runtime sessions](docs/runtime.md)
connect `Node`/`Device` to cached JS and owner histories, and document remaining
partial root, publication and device-validation limits.
