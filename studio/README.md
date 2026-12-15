# Bricks Game Studio

VS Code Explorer and Monaco TypeScript game editor with verified TET builds and an embedded Schwi
simulator running the real C++ runtime. See [the compiler](../docs/compiler.md).

Requires Node.js 24+, npm, CMake and an activated Emscripten SDK. Build dependencies
are downloaded during installation; the built application uses local assets.

```sh
npm ci --prefix ts
npm ci --prefix studio
npm --prefix studio run build:wasm
npm --prefix studio run build:deployment
npm --prefix studio run build
npm --prefix studio run dev
```

Studio is the Editor of [the app](../docs/app.md) (`src/app.ts`), whose Prepare and Play are the admin page's own screens.
Open the development server's localhost URL; it opens in Prepare. Press the pen for the Editor, and **▶** at the top right, Build
and run, F5: the example plays on simulated devices, with [simulated players](../docs/tutorial.md). `?open=editor` opens the
Editor at once. Real devices need the admin page beside Studio, as `tet studio` and the site serve it. The menu bar holds the rest
([Studio's menus](../docs/tutorial.md#studio)): File creates, opens and saves projects, opens the
[examples](../docs/tutorial.md#examples) (GhostBuster, Snake and Discovery trail), and exports the
package, the built game `<name>.tet` and its setups as `tet build` writes them, for the
[admin page](../docs/admin.md#prepare); Edit is the editor's; Build builds (Ctrl+B) or builds and runs;
View shows the Scenario editor, which edits devices, setup values and timed actions on the authoring
map, and Deploy & monitor devices, which connects a host root or USB serial root and installs the
current built package. Build problems open their source locations.

For shared hosting, copy `studio/dist/` to `studio/` within the admin web directory
and visit `/studio/`. The admin service serves exactly the files listed in the
build's `dist/hosted-files.txt` ([admin hosting](../docs/admin-internals.md)).
Remote browser compilation requires HTTPS with
`Cross-Origin-Opener-Policy: same-origin` and
`Cross-Origin-Embedder-Policy: require-corp`; ordinary remote HTTP is insufficient.
The local development and admin servers already set these headers.

```sh
npm --prefix studio run check
npm --prefix studio test
# With the development server running; supply installed Playwright/Chromium paths if needed:
npm --prefix studio run test:browser
npm --prefix studio run test:simulator # Starts its own; on the built Studio.
npm --prefix studio run test:explorer
npm --prefix studio run test:projects
npm --prefix studio run test:examples
npm --prefix studio run test:menu
npm --prefix studio run test:scenario
npm --prefix studio run test:deployment-browser
npm --prefix studio run test:runtime-problems
npm --prefix studio run test:definition-diagnostics
npm --prefix studio run test:editor-imports
```

[All browser tests at once](../docs/development.md#browser-tests), on servers of their own: `node scripts/browser-tests.mjs studio`.
`PLAYWRIGHT_MODULE`, `CHROMIUM_PATH` and `STUDIO_URL` select the browser harness.
`EMCMAKE`, `STUDIO_WASM_BUILD` and `BUILD_JOBS` configure simulator builds.
