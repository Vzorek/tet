# ESP32-S3 organizer host

Standalone shared-C++ host with SD journaling, a private authenticated Wi-Fi AP
and USB host connection to a separate Espressif TET root. Read the
[hosting contract](../../docs/admin-internals.md) before provisioning.

Requirements: ESP-IDF 6.1, an ESP32-S3 with PSRAM (defaults: 8 MiB octal), sufficient
flash (defaults: 8 MiB), a preformatted FAT SD card and a powered USB OTG host port.
Configure actual board memory, SD pins/pullups and USB VBUS wiring; defaults are
not a claim that every S3 board has those connections.

```sh
idf.py -C admin/esp -B /tmp/bricks-admin-esp set-target esp32s3
idf.py -C admin/esp -B /tmp/bricks-admin-esp menuconfig
idf.py -C admin/esp -B /tmp/bricks-admin-esp build
```

In **Tet organizer**, set the AP/HTTP password (12–63 characters), SSID and
SDMMC CLK/CMD/D0 pins. The default empty password deliberately prevents hosting.
Copy the complete compiled Wasm web directory to `/web` on the SD card, then mount
the card in the host. `/workspace` is created on first successful startup.

**Updating the host firmware: copy the web directory again.** Each admin version's page
must match its firmware, and the firmware checks every asset it serves at startup
(`index.html`, `app.js`, `style.css`, `browser-store.js`, `live.js`, `setups.js`, `core.js`,
`core.wasm`). A card prepared for an older version lacks `live.js` (added with the live view) or `setups.js`,
so the host stops at startup with "Copy the complete compiled admin web directory to SD
/web first" on UART until the new directory is copied. The workspace under `/workspace`
is kept; replace only `/web`.
No card formatting or existing workspace removal is automatic.

After flashing using the board's normal programming connection, join the configured
AP and open `http://192.168.4.1/?mode=service`. HTTP user is `admin`, password is the
configured AP password. Browser mode is also available on that origin. The host
logs over UART because USB OTG is used for the root. Connect the root before the
first root request. Current TET firmware needs the bounded library-query extension
for catalog/session readback. A failed/disconnected console requires reconciliation
and deliberate host restart; no commands are replayed.

The cross-build and journal fault-injection tests do not replace physical SD
power-cut, Wi-Fi or USB validation on the target board.
