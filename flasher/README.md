# Flasher

A page that installs Tet's firmware on devices; how it behaves and why: [flasher](../docs/flasher.md).

```sh
source "$IDF_PATH/export.sh"
python3 flasher/make.py ~/.cache/tet-flasher/static       # for games, full radio power; --page: the page only
python3 -m http.server -d ~/.cache/tet-flasher/static 8095    # http://localhost:8095
```

That folder is what a web host serves. Tests, with `PLAYWRIGHT_MODULE` and `CHROMIUM_PATH` as for the admin's:

```sh
node flasher/test/page.mjs ~/.cache/tet-flasher/static
# On a board, with a bench build only:
python3 flasher/make.py ~/.cache/tet-flasher/bench --bench
benchd lease soc=esp32c3 --ttl 15m -- node flasher/test/board.mjs ~/.cache/tet-flasher/bench keep
benchd lease soc=esp32s3 psram=octal --ttl 15m -- env USB=1a86:55d3 node flasher/test/board.mjs ~/.cache/tet-flasher/bench erase
```
