# TET devices

One folder per device type. The folder's name is the device type, and the folder
holds everything specific to that device: its ESP-IDF project (or other build),
its `app_main`, its partition table and storage sizes, its sdkconfig and its
bench scripts. Code shared by every device stays in [`include`](../include);
[`bench.py`](bench.py), which drives leased boards over benchd, is shared by the
device folders' bench scripts. What each device is:
[devices](../docs/devices.md).

| Device type | Folder | What it is |
| --- | --- | --- |
| `semaphore` | [`semaphore/`](semaphore/) | ESP32-C3 bench console: ESP-NOW radio, line console over USB Serial/JTAG, a partial root or a resident |
| `rg_box` | [`rg_box/`](rg_box/) | Original routing-system ESP32 box: 320×240 display, touch buttons, MFRC522 reader, DAC speaker and UART console; a partial root or resident ([interaction layer](../docs/devices.md)) |
| `logic-v2.0` | [`logic-v2.0/`](logic-v2.0/) | RoboticsBrno's Logic v2.0 (ESP32-S3): its ten buttons, two LED strips and buzzer, console over UART0; a partial root or a resident |
| `logic-v2.1` | [`logic-v2.1/`](logic-v2.1/) | RoboticsBrno's Logic v2.1: the same with the buttons on other pins. Both build the one firmware in [`logic/`](logic/) with their own `main/pins.hpp` |
| `robodeck` | [`robodeck/`](robodeck/) | RoboticsBrno's RoboDeck (ESP32-S3 Saturn board, 64×64 LED panel behind an RP2350): BOOT and a D-pad module, the panel, console over UART0; a partial root or a resident. Hardware and sources: [`robodeck/HARDWARE.md`](robodeck/HARDWARE.md) |
| `s3-root` | [`s3-root/`](s3-root/) | ESP32-S3 N16R8 (16 MiB flash, 8 MiB PSRAM): the same console over UART0, a full root when chosen as root, else a resident |

`idf.py build` makes images for games, at full radio power (20 dBm); these are what
[`scripts/firmware.py`](../scripts/firmware.py) builds and the [flasher](../docs/flasher.md) offers. The bench's images add
`-DTET_BENCH=ON`, which puts `common/bench.defaults` (low power) over the device's `sdkconfig.defaults`; the bench scripts
flash nothing else. `common/power.cmake` keeps the `sdkconfig` in the build directory, so each build directory is for one or
the other ([radio power](../docs/devices.md#radio-power)).

## device.json and photos

Every firmware folder (one with `CMakeLists.txt` and `main/`) has a `device.json`; `scripts/firmware.py` fails without it. It
is all the build and the flasher know of the device type:

```json
{
  "name": { "en": "Semaphore", "cs": "Semafor" },
  "description": { "en": "ESP32-C3 board with lamps; console over USB", "cs": "Deska ESP32-C3 se světly; konzole přes USB" },
  "chip": "esp32c3",
  "root": ["partial", "full-via-computer"],
  "photos": ["photos/front.webp"]
}
```

- `chip` is the ESP-IDF target, the same as `CONFIG_IDF_TARGET` in `sdkconfig.defaults`; the build checks that they agree.
- `root` lists the roots the type can be: `"partial"`, then `"full"` for a full root alone and `"full-via-computer"` for the
  gateway of a full root on a computer, which every type can be
  ([which device can be the root](../docs/devices.md#one-of-them-is-the-root)). The build checks the list, and
  `ts/test/device-types.test.ts` that `ts/analysis/device-types.ts` says the same.
- `tested`, `false` for a type whose firmware has never run on a board of it (`logic-v2.1`, `robodeck`): the flasher then
  says "not yet tested on a board". Left out, it is `true`. Set it to `true`, or drop it, once the firmware has run on one.
- `photos` are paths within the folder, the first being what the flasher shows to choose the type by. None yet: the flasher then
  draws a board with the chip on it.

A photo goes into `<folder>/photos/`: WebP (or JPEG, PNG), 4:3, 800×600, the whole board on a plain background, at most 200 KB
(the build fails over that). For example `cwebp -q 80 -resize 800 600 board.jpg -o devices/semaphore/photos/front.webp`.

## semaphore

```sh
source "$IDF_PATH/export.sh"
idf.py -C devices/semaphore -B ~/.cache/semaphore-bench -DTET_BENCH=ON build
```

`bench.py` flashes `semaphore.bin` from that build directory onto boards leased
through benchd; `partial_bench_test.py` is the three-board run of
[games with a partial root](../docs/architecture.md).

## s3-root

```sh
source "$IDF_PATH/export.sh"
idf.py -C devices/s3-root -B ~/.cache/s3-root-bench -DTET_BENCH=ON build
benchd lease soc=esp32s3 psram=octal --ttl 20m \
    -- python devices/s3-root/root_bench_test.py ~/.cache/s3-root-bench \
       <full-charging package dir> <out dir> [--no-flash]
```

`root_bench_test.py` is the one-board run of an s3-root as a full root
([devices](../docs/devices.md)); the package dir is the output of
`game-build-cli.js --project games/<game>/tsconfig.json`. After its restart and its crash the root
first listens for another root ([falling back](../docs/devices.md#falling-back)); the script makes it hear only itself
from boot on, since `hear` ends with a restart and another bench's root would keep it an ordinary device, and reads its
state and journal once it is the root again.

## Four boards

```sh
(cd ts && npm run compile && node dist/analysis/game-build-cli.js \
    --project games/full-bench/tsconfig.json --out-dir <package dir>)
benchd lease soc=esp32s3 psram=octal --slot a:soc=esp32c3 --slot b:soc=esp32c3 --slot c:soc=esp32c3 --ttl 15m \
    -- python devices/full_bench_test.py <part> <out dir> <s3-root build> <semaphore build> <package dir>
```

[`full_bench_test.py`](full_bench_test.py) plays a game with a full root on an s3-root and three semaphores.
Its parts, in order: `flash`, `play`, `soak <minutes>`, `life`.

## rg_box

```sh
source "$IDF_PATH/export.sh"
idf.py -C devices/rg_box -B ~/.cache/rg-box-bench -DTET_BENCH=ON build
```

See [RG box display and input](../docs/devices.md) for the screen format,
adapter example, native status bar, game-owned main/popup panels, pin mapping, reader workflows,
audio cues and hardware validation limits.
