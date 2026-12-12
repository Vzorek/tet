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
| `logic2` | [`logic2/`](logic2/) | RoboticsBrno's Logic v2.0 and v2.1 (ESP32-S3): its ten buttons and two LED strips, console over UART0; a partial root or a resident |
| `robodeck` | [`robodeck/`](robodeck/) | RoboticsBrno's RoboDeck (ESP32-S3 Saturn board, 64×64 LED panel behind an RP2350): BOOT and a D-pad module, the panel, console over UART0; a partial root or a resident. Hardware and sources: [`robodeck/HARDWARE.md`](robodeck/HARDWARE.md) |
| `s3-root` | [`s3-root/`](s3-root/) | ESP32-S3 N16R8 (16 MiB flash, 8 MiB PSRAM): the same console over UART0, a full root when chosen as root (with a LittleFS history archive), else a resident |

`idf.py build` makes images for the bench, with little radio power. Images for games also take
`common/field.defaults`, which has full power.

## semaphore

```sh
source "$IDF_PATH/export.sh"
idf.py -C devices/semaphore -B /tmp/semaphore-build build
```

`bench.py` flashes `semaphore.bin` from that build directory onto boards leased
through benchd; `partial_bench_test.py` is the three-board run of
[games with a partial root](../docs/architecture.md).

## s3-root

```sh
source "$IDF_PATH/export.sh"
idf.py -C devices/s3-root -B /tmp/s3-root-build build
benchd lease soc=esp32s3 psram=octal --ttl 20m \
    -- python devices/s3-root/root_bench_test.py /tmp/s3-root-build \
       <full-charging package dir> <timers package dir> <out dir> [--no-flash]
```

`root_bench_test.py` is the one-board run of an s3-root as a full root
([devices](../docs/devices.md)); the package dirs are the output of
`game-build-cli.js --project games/<game>/tsconfig.json`.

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
idf.py -C devices/rg_box -B /tmp/rg-box-build build
```

See [RG box display and input](../docs/devices.md) for the screen format,
adapter example, native status bar, game-owned main/popup panels, pin mapping, reader workflows,
audio cues and hardware validation limits.
