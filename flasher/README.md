# Flasher

A page that installs Tet's firmware on devices; how it behaves, where the firmware comes from and why: [flasher](../docs/flasher.md).
It is published at https://vzorek.github.io/tet/ by the `firmware` GitHub Action.

A local site, with ESP-IDF's environment, npm and cmake:

```sh
scripts/firmware.py build ~/.cache/tet-firmware/stage        # every firmware, full radio power
scripts/firmware.py site ~/.cache/tet-firmware/out ~/.cache/tet-firmware/stage
```

`out` is what Pages serves: the page, and the firmware under `firmware/`, which the page reads by default. Open the page with
`?index=<URL of index.json>` to use other firmware.

Tests, with `PLAYWRIGHT_MODULE` and `CHROMIUM_PATH` as for the admin's; the firmware is served at another origin, with CORS, as
Pages serves it (`FIRMWARE_PORT` fixes its port):

```sh
node flasher/test/page.mjs ~/.cache/tet-firmware/out
python3 scripts/firmware_test.py
# On a board, with a bench build only:
scripts/firmware.py build ~/.cache/tet-firmware/bench-stage --bench
scripts/firmware.py site ~/.cache/tet-firmware/bench --bench ~/.cache/tet-firmware/bench-stage
benchd lease soc=esp32c3 --ttl 15m -- node flasher/test/board.mjs ~/.cache/tet-firmware/bench keep
benchd lease soc=esp32s3 psram=octal --ttl 15m -- env USB=1a86:55d3 DEVICE=s3-root node flasher/test/board.mjs ~/.cache/tet-firmware/bench erase
```
