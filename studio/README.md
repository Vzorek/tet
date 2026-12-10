# Bricks Game Studio

Published LAN instance: [studio.example.org](https://studio.example.org/).
[Deployment and service lifecycle](docs/lan-hosting.md).

VS Code Explorer and Monaco TypeScript game editor with verified TET builds and an embedded Schwi
simulator running the real C++ runtime. See the [feature contract](docs/development-environment.md)
for storage, replay, hosting and verification boundaries.

Requires Node.js 24+, npm, CMake and an activated Emscripten SDK. Build dependencies
are downloaded during installation; the built application uses local assets.

```sh
npm ci --prefix tet/ts
npm ci --prefix studio
npm --prefix studio run build:wasm
npm --prefix studio run build:deployment
npm --prefix studio run build
npm --prefix studio run dev
```

Open the development server's localhost URL. Build the example, Run simulation,
then use the time slider or Play. Its scenario starts the game at three seconds.
Select a player and send `discover` to exercise its adapter and rendered output.
Use Projects to create, duplicate or archive games. Expand Scenario editor to
edit devices, setup values and timed actions on the authoring map. Build problems
open their source locations. Expand Deploy & monitor devices to connect a host
root or USB serial root and install the current built package.
Edit `game.ts`, rebuild, and rerun to change behavior. Export package produces
bytes installable through the organizer's existing package workflow.

For shared hosting, copy `studio/dist/` to `studio/` within the admin web directory
and visit `/studio/`. The admin service serves exactly the files listed in the
build's `dist/hosted-files.txt` ([admin hosting](../admin/docs/platform-hosting.md#optional-game-development-page)).
Remote browser compilation requires HTTPS with
`Cross-Origin-Opener-Policy: same-origin` and
`Cross-Origin-Embedder-Policy: require-corp`; ordinary remote HTTP is insufficient.
The local development and admin servers already set these headers.

```sh
npm --prefix studio run check
npm --prefix studio test
# With the development server running; supply installed Playwright/Chromium paths if needed:
npm --prefix studio run test:browser
npm --prefix studio run test:explorer
npm --prefix studio run test:projects
npm --prefix studio run test:scenario
npm --prefix studio run test:deployment-browser
npm --prefix studio run test:runtime-problems
npm --prefix studio run test:definition-diagnostics
```

`PLAYWRIGHT_MODULE`, `CHROMIUM_PATH` and `STUDIO_URL` select the browser harness.
`EMCMAKE`, `STUDIO_WASM_BUILD` and `BUILD_JOBS` configure simulator builds.
