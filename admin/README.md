# Tet organizer admin

The organizer's pages for running a game:
[one screen with a map](docs/organizer-menu.md), backed by one C++ core. Devices join a game by
themselves; optionally give some named numeric values (`020000000001 team=1`) and cards a class
and values by UID or label (`colour=2 truck load=1`, [card rows](docs/workspace.md#card-rows)), then export a
TET setup or the frozen setup from a session draft. Runs in a browser using
WebAssembly + IndexedDB or through a native local service using disk storage.
To try the pages against a simulated root, with no boards and one command, see
[workflows](docs/workflows.md#trying-them).
See the [workspace contract](docs/workspace.md), [root controls](docs/root-control.md)
and [package installer](docs/game-packages.md) for behavior and limits.
See [Android/ESP32-S3 hosting](docs/platform-hosting.md) for platform builds and
[session associations](docs/session-associations.md) for durable runtime history.

Build the laptop service and host tests:

```sh
cmake -S admin -B /tmp/bricks-admin-native
cmake --build /tmp/bricks-admin-native -j 4
ctest --test-dir /tmp/bricks-admin-native --output-on-failure
/tmp/bricks-admin-native/admin-service /tmp/my-admin-workspace /tmp/bricks-admin-native/web 8787
```

Open `http://127.0.0.1:8787/?mode=service`.

Build browser mode with an activated Emscripten SDK:

```sh
emcmake cmake -S admin -B /tmp/bricks-admin-wasm
cmake --build /tmp/bricks-admin-wasm -j 4
```

This also makes `/tmp/bricks-admin-wasm/static`: the [page that needs no service](docs/platform-hosting.md#offline), for
any web host with https, which works offline with the root at the computer's USB. To try it on this computer,
open `http://localhost:8080` in Chrome, Edge or Firefox after

```sh
python3 -m http.server 8080 --bind 127.0.0.1 --directory /tmp/bricks-admin-wasm/static
```

and test it with `python3 admin/test/offline.py /tmp/bricks-admin-wasm/static` and `node admin/test/usb.mjs /tmp/bricks-admin-wasm/static`.

To have both modes on one origin, give the native service `/tmp/bricks-admin-wasm/web`
as its second argument and open `/?mode=browser` or `/?mode=service`. Browser and service workspaces are intentionally separate.
No automatic mode fallback hides a storage failure.

Run the browser checks against a fresh service workspace with both sets of assets:

```sh
ADMIN_URL=http://127.0.0.1:8787 node admin/test/browser.mjs
```

Check the Wasm core at the workspace's limits, the way the browser store calls it, the
live view's page logic, and the pages' texts and colours (all in Node, no browser):

```sh
node admin/test/wasm-store.mjs /tmp/bricks-admin-wasm/web
node admin/test/live-page.mjs
node admin/test/page-texts.mjs
```

Install Playwright/Chromium in your test environment. `PLAYWRIGHT_MODULE` and
`CHROMIUM_PATH` optionally select existing installations. The script tests real
Wasm/IndexedDB and HTTP/file modes, not mocked domain logic. The build copies web
assets at CMake configure time: rerun configuration after editing web files.

Admin 0.22.1, like 0.17.0, reads BADMIN01 through BADMIN07 workspaces and writes BADMIN08, which has the live view's maps without device placements (now in the setup on the root) and
names tables, on the next save; older admin binaries cannot read it, so upgrade all writers together. The
[workspace doc](docs/workspace.md#current-workflow) describes the setup rows and the format history. Draft seeds are planning metadata; TET’s root still
chooses the actual session nonce. Exports require root validation before deployment.

To connect a root, append the root's serial path to the service command:

```sh
/tmp/bricks-admin-native/admin-service /tmp/my-admin-workspace /tmp/bricks-admin-wasm/web 8787 /dev/ttyACM0
```

Close other serial monitors first. Both workspace modes can refresh root status,
upload a draft's frozen setup, create a paused runtime session and start/pause it.
Use *Install a game from a file* while setting up to inspect and install a compiled TET game (up to
64 KiB) while the root is paused. See [package installation](docs/game-packages.md)
for verification and revision-selection rules. No commands are retried automatically;
see [uncertain outcomes and recovery](docs/root-control.md#ambiguity-and-recovery).

Test the HTTP/serial proxy without hardware (add `--browser` with Wasm assets and
Playwright installed to exercise both page modes):

```sh
python3 admin/test/root_service.py /tmp/bricks-admin-native/admin-service /tmp/bricks-admin-wasm/web --browser
```

*Show the games on the root* shows installed revisions and which one new sessions select.
Creation records the verified runtime association in the chosen workspace. If that
save fails, reload and let *Make ready* take up the run, or link it there;
do not create another runtime session merely to retry a workspace save.
Catalog and session readback require TET firmware with the
[library-query extension](../tet/docs/console-library.md).

The map screen shows a running game's devices with their values, named by the game build's
`names.txt`, and playing-field maps where you place static devices over an optional
background image; it needs a full root with the
[live-view queries](../tet/docs/console-library.md#live-views). See the [live view](docs/live-view.md),
which also explains how to try it against a simulated root with no boards.

The optional [Game Studio](../studio/README.md) edits, verifies and simulates game
packages in the browser. Copy its compiled `dist/` contents, including the
`hosted-files.txt` list the build writes, to `web/studio/` in your hosting
directory to serve it at `/studio/`; localhost or HTTPS with the
documented isolation headers is required for browser compilation.
