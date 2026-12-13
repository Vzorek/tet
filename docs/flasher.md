# Flasher

A web page that puts Tet's firmware on a device over USB, in Chrome, Edge or a recent Firefox. It is served by GitHub Pages
together with the firmware, [the app](app.md) and the [admin page](admin.md): a version tag (`v*`) builds the firmware of every device type and adds it
there as a release.

## The site

`https://tet.vzorek.com/` has:

- `/`: the flasher;
- `/app/`: [the app](app.md), Studio with its compiler and simulator, and the admin page that needs no service at `/app/admin/` in
  it, for real devices;
- `/admin/`: the [admin page](admin.md) that needs no service, with a board at the browser's USB as the root
  ([how it works](admin-internals.md#the-hosts)): the app without its Editor;
- `/firmware/`: `index.json` and the firmware's files.

The flasher links to the app by the eye (**Tet**), and the admin page, also in the app, to the flasher by the chip (**Flasher**).
The flasher asks first when leaving loses its list of devices done or its console, and offers no link while it writes; the admin
page asks first while a root is connected, as leaving lets go of it. Each page has its own service worker, beside it, which keeps
that page's files only (`keep.cmake`): the flasher's in `/`, under the name `tet-flasher`, the admin page's in `/admin/`, under
`tet-admin`, the app's in `/app/`, under `tet-app`, with the admin page in it, which has none of its own. A browser keeps them apart
by scope, the nearest one serving a page. The app and `/admin/` are of one origin, and share what the browser keeps: the workspace
of the admin page that needs no service is the same in both.

The app's compiler needs a page isolated from other sites (`crossOriginIsolated`), which GitHub Pages cannot say in its headers. The
app's service worker adds them (`Cross-Origin-Opener-Policy`, `Cross-Origin-Embedder-Policy`; `ISOLATED` of `keep.cmake`), and the
app loads once more on its first visit, when that worker first serves it (`studio/src/main.ts`).

## Using it

1. Choose the device type by its photo (its name is in the tooltip). Types without a photo show a drawn board with their chip.
2. Choose the build, newest first: branch, commit, date and version. By default the newest of the type.
3. Plug in the device and press the button. The browser asks which port it is.

The page then:

- refuses a device whose chip is not the type's (an `s3-root` build on an ESP32-C3), and one with too little flash or PSRAM;
- downloads every part of the build and checks its size and SHA-256 against `index.json`, before anything is erased;
- keeps the device's data when its partition table is the build's, and asks before erasing it otherwise;
- writes each part at its offset, has esptool-js read each back (MD5), restarts the device and waits for `TET READY`.

The log under the button shows everything, and doubles as a serial console. A device done a moment ago is not done again without
asking. The page works offline once it was opened: its service worker keeps the page, and the page keeps `index.json` and the
newest build of every type in the Cache Storage `tet-flasher-firmware`.

The page reads `firmware/index.json` beside itself, relative to its own address, so a copy of the site on another host offers
that host's firmware.

Query parameters: `index=<URL>` reads another `index.json` (a local build, for trying), `device=<type>`, `version=<version or commit
prefix>`, `lang=en|cs`, `speed=921600|460800|115200`, `erase=1`, `log`.

## The pipeline

`scripts/firmware.py` does all of it; the GitHub Action `.github/workflows/firmware.yml` only runs it.

- **`build STAGE`** builds every folder of `devices/` that has `CMakeLists.txt` and `main/`, for the chip in its
  `sdkconfig.defaults`, at full radio power. It fails when a folder has no `device.json`, when
  `device.json`'s chip is not the target, when its `root` lists no partial root or an unknown one, or when a photo is too big. It writes the parts named by `flasher_args.json`'s
  `flash_files`, and the photos, under their hashes into `STAGE/files/`, and one entry for each device into
  `STAGE/entries.json`. A new device folder needs no change to the script.
- **`site SITE STAGE…`** adds the entries to `SITE/firmware/index.json`, copies their files into `SITE/firmware/files/`, drops old
  builds and the files that only they used, and puts the flasher's page at `SITE/`, the admin page at `SITE/admin/` and the app at
  `SITE/app/`. All are built anew each time, before anything of the old ones is removed, so a page that does not build leaves the site's pages as they
  were. The flasher's page needs npm (esptool-js); the admin page is the WebAssembly build of `admin/` with Emscripten (`emcmake`),
  configured with `-DADMIN_FLASHER=../`, which gives it its link to the flasher (`admin_page`); without `emcmake` on `PATH`,
  `site` refuses. The app is Studio's build (`npm run build` in `studio/`, after its WebAssembly, so Node.js 24 and Emscripten
  too), with a copy of the admin page at `app/admin/` whose link to the flasher is `../../` and whose service worker is dropped
  (`app_page`); `--studio DIR` takes a Studio built already, such as `studio/dist`.
- **`publish [STAGE]`** builds unless given a stage, takes the `firmware` branch of `origin`, runs `site` on it, and pushes it back
  as a single commit without parents. It pushes with `--force-with-lease`; if another publish came in between, it starts again
  from the new tip, up to five times.

The Action has three jobs: `build` in the `espressif/idf:v6.1` container, on a push to any branch but `firmware` that changes
what firmware or the pages are made of (`devices/`, `include/`, `bricks.commit`, the flasher's page, the admin page's `admin/web/`,
`admin/offline/`, `admin/src/`, `admin/include/` and `admin/CMakeLists.txt`, the app's `studio/`, `ts/` and `simulator/`,
`scripts/firmware.py`, the workflow), on every `v*` tag and on `workflow_dispatch`; `publish`, only for a tag or
`workflow_dispatch`, which installs Node.js 24 (`setup-node`) and Emscripten (`setup-emsdk`, a pinned version, cached) and runs `publish stage` with the build's artifact; `deploy`, which deploys the tip of the
`firmware` branch to GitHub Pages. `workflow_dispatch` with `deploy_only` runs `deploy` alone. Builds of one branch cancel the older ones still running, except on `main`, whose every commit
is kept. Deploys are in one concurrency group: a waiting deploy is replaced by a newer one, which deploys a tip that has
everything. The build caches ccache and the component manager's downloads, keyed by `bricks.commit` and the locks.

Only `publish` writes (`contents: write`), only `deploy` deploys (`pages: write`, `id-token: write`); the rest read.

### Radio power

Published firmware is for games: every device's `sdkconfig.defaults` sets `CONFIG_ESP_PHY_MAX_WIFI_TX_POWER=20`, so the radio
starts at 20 dBm and `radio_power.hpp` keeps it there, as in any plain build ([radio power](devices.md#radio-power)). Every build
starts from a fresh `sdkconfig` in its build directory (`-DSDKCONFIG=`), made from the defaults alone, so no earlier build can carry
the bench's power into it. `build` then checks the resulting `sdkconfig` and fails if the power is not 20 dBm. Each entry of
`index.json` says its `power`, and the page shows it. `build --bench` builds with `-DTET_BENCH=ON`, 10 dBm from boot and 2 dBm
after, for a table full of boards; those entries say `"power": "bench"` and `site` and `publish` refuse them, as they refuse
builds of uncommitted changes, unless `site --bench` is given for trying the page locally.

### Pruning

A build is named by its tag or branch. Each tag keeps its build, a release, while the tag is on `origin`; of `main`, the builds of
the newest 20 commits stay (`--keep`); of every other branch, the newest commit only. Builds of tags and branches that are no
longer on `origin` are dropped at the next publish. A rebuild of the same commit on the same branch replaces its
entry. Files are named by their content, so a part that did not change between commits is stored once.

## index.json

`firmware/index.json` beside the page (`https://tet.vzorek.com/firmware/index.json` on Pages), schema 1. Paths are relative to it. Builds are newest first; one entry per
device type and commit:

```json
{
  "schema": 1,
  "builds": [
    {
      "device": "semaphore",
      "name": { "en": "Semaphore", "cs": "Semafor" },
      "description": { "en": "…", "cs": "…" },
      "chip": "esp32c3",
      "root": ["partial", "full-via-computer"],
      "flash": { "size": "4MB", "mode": "dio", "freq": "80m" },
      "psram": false,
      "commit": "<40 hex digits>",
      "branch": "main",
      "version": "0.1.0",
      "bricks": "<bricks commit>",
      "date": "2026-12-12T10:00:00Z",
      "power": "field",
      "parts": [{ "offset": 0, "path": "files/<hash>.bin", "size": 26176, "sha256": "…", "md5": "…" }],
      "photos": ["files/<hash>.webp"]
    }
  ]
}
```

- `device` is the folder in `devices/`; `name`, `description`, `chip`, `root` and `photos` come from its `device.json`.
- `chip` is ESP-IDF's target; the page compares it with esptool-js's chip name (`esp32c3` is `ESP32-C3`).
- `flash` is `flasher_args.json`'s `flash_settings`; `psram` whether the build needs PSRAM (`CONFIG_SPIRAM`).
- `version` is `devices/VERSION`; the image itself says `<version>-<commit, 8 digits>`. `bricks` is `bricks.commit`.
- `date` is when it was built, in UTC.
- `md5` is there for esptool-js, which checks what it wrote by MD5; the SHA-256 is what the page checks a download by.

A change to this shape changes `schema`; the page refuses an index of another schema.

## Where it is published, and why

GitHub Pages, at `https://tet.vzorek.com/`: the page at the root, the admin page under `admin/`, the firmware under `firmware/`. Pages serves every file
with `Access-Control-Allow-Origin: *`, so a flasher served elsewhere (Studio's host, a local server) can read the index and the
parts too. GitHub Release assets were turned down: their downloads redirect from `github.com` to
`release-assets.githubusercontent.com`, and neither answer has `Access-Control-Allow-Origin`, so a browser refuses them. The
`firmware` branch holds what Pages serves, so that each publish can add to what earlier ones left; it is one commit without
history, so old binaries do not pile up in the repository. Binaries are never committed to `main`.

Pages is set up once in the repository's settings: Pages, Source: GitHub Actions.

## Manual publishing

```sh
gh workflow run firmware.yml --ref <branch>
```

runs the same Action on GitHub for that branch: it builds, publishes and deploys, so that both pages and the firmware are on
`https://tet.vzorek.com/` once it is done. To build on this computer instead, from a clean checkout with ESP-IDF's environment, npm,
cmake and an activated emsdk:

```sh
scripts/firmware.py publish && gh workflow run firmware.yml -f deploy_only=true
```

The first builds and pushes the `firmware` branch, the second has the Action deploy that branch to Pages.

To try the page with a local build:

```sh
scripts/firmware.py build ~/.cache/tet-firmware/stage
scripts/firmware.py site ~/.cache/tet-firmware/out ~/.cache/tet-firmware/stage
```

and serve `out` (the admin page at `out/admin/`) with any server that sends `Access-Control-Allow-Origin: *` for the firmware; the
[flasher's README](../flasher/README.md) has the commands and tests.
