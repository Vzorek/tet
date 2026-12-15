# Flasher

A page that installs Tet's firmware on devices; how it behaves, where the firmware comes from and why: [flasher](../docs/flasher.md).
It is published at https://tet.vzorek.com/ by the `firmware` GitHub Action, with the admin page at https://tet.vzorek.com/admin/.

A local site, with ESP-IDF's environment, npm, cmake and an activated emsdk:

```sh
scripts/firmware.py build ~/.cache/tet-firmware/stage        # every firmware, full radio power
scripts/firmware.py site ~/.cache/tet-firmware/out ~/.cache/tet-firmware/stage
```

`out` is what Pages serves: the page, the admin page under `admin/`, and the firmware under `firmware/`, which the page reads by
default. Open the page with
`?index=<URL of index.json>` to use other firmware.

[All browser tests at once](../docs/development.md#browser-tests), on servers of their own: `node scripts/browser-tests.mjs --stage <stage> flasher`.

One by one, with `PLAYWRIGHT_MODULE` and `CHROMIUM_PATH` as for the admin's; the firmware is served at another origin, with CORS, as
Pages serves it (`FIRMWARE_PORT` fixes its port):

```sh
node flasher/test/page.mjs ~/.cache/tet-firmware/out
python3 admin/test/offline.py ~/.cache/tet-firmware/out/admin     # the admin page as the site has it
python3 scripts/firmware_test.py
# On a board, with a bench build only:
scripts/firmware.py build ~/.cache/tet-firmware/bench-stage --bench
scripts/firmware.py site ~/.cache/tet-firmware/bench --bench ~/.cache/tet-firmware/bench-stage
benchd lease soc=esp32c3 --ttl 15m -- node flasher/test/board.mjs ~/.cache/tet-firmware/bench keep
benchd lease soc=esp32s3 psram=octal --ttl 15m -- env USB=1a86:55d3 DEVICE=s3-root node flasher/test/board.mjs ~/.cache/tet-firmware/bench erase
```
