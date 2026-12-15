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
- `tested`, `false` for a type whose firmware has never run on a board of it (`logic-v2.1`): the flasher then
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

## From the browser

[`tooling/test/authoring/boards`](../tooling/test/authoring/boards) plays Tet as an organizer does, in a real Chromium with the installed
`tet`, with a board as the root, and compares what the page shows with what every board's console says. Each part claims its own
boards and gives them back.

```sh
tooling/test/authoring/boards/firmware.sh <out>                    # the bench builds, the page without a service, tet, the simulated boards
export TET_TGZ=<out>/package/tet.tgz TET_BOARDS_FIRMWARE=<out>/firmware TET_BOARDS_PAGE=<out>/page
export TET_BOARDS_PYTHON=<a python with esptool and pyserial, as ESP-IDF's>
cd tooling/test/authoring/boards
node run.mjs benches                                               # what the bench has, and how each type would be claimed
TET_BOARDS_MAP=<map.json> node run.mjs ports                       # or what is plugged in here, and how the map finds it; opens no port
TET_BOARDS_HANDS=1 node run.mjs first-boot full partial offline    # or some of them, also as $TET_BOARDS_PARTS
```

`firmware.sh` builds here, or on the computer that `$TET_BUILD_SSH` reaches, and brings back what a flash needs. The pictures and the consoles, step by
step, go to `$TET_REVIEW/boards-<part>/review.html` (`build/authoring` by default), and each board's whole console to `$TET_REVIEW/consoles`.
The next run of a part replaces its pictures; those of a part that failed stay in `$TET_REVIEW/boards-<part>-failed-<UTC time>`.

| Part | Boards | Plays | Minutes |
| --- | --- | --- | --- |
| `first-boot` | each of `rg_box`, `logic-v2.0`, `logic-v2.1`, `robodeck` alone | the firmware without a game, for a type's first run on a board; others with `$TET_BOARDS_TYPES`, a type twice for two of it | 2 each |
| `full` | `s3-root`, two `semaphore`; with a third, `rg_box`, Logic and `robodeck` if there | the app of `tet studio`, the game in `boards/game`: the s3-root a full root, devices linked by MAC, by colour and marking, by name and by hand | 8, and 5 with a person |
| `partial` | three `semaphore`; with Logic and `robodeck` if there | the admin page of `tet root`, [flag race](../ts/games/flag-race): a semaphore a partial root | 5 |
| `offline` | `s3-root`, `semaphore` | the admin page without a service, the root at the browser's Web Serial | 4 |

The boards are flashed, reset and wiped one after another, seconds apart, as a radio that starts takes the most power: each board adds about
15 seconds to a part. The boards of the map that a part does not use fall silent (`isolate 1`) first, until they restart: one left on from an
earlier game would give it to a root that restarts, and so to all its players ([the register](../docs/sessions.md#the-register)).

The first time, a board that runs something other than Tet takes longer, as its whole flash is copied: about 7 minutes for 16 MB over a UART,
1 for 4 MB. A lease ends after two hours whatever is renewed, so no part may take that long.

**Which board is which.** Several types have the same chip, and some the same module, so `identify.mjs` decides before anything is erased,
from all of these, and leaves the board as it is when they disagree or do not say enough:

- **Before the claim**, read anew each time: the words of the bench must name the type (a bare ESP32-C3 board is a `semaphore`, an N16R8 DevKit an
  `s3-root`), and its tags must fit no other board. Give each ESP32-S3 bench a tag of its own, as `board=robodeck`.
- **After it**: the chip, its flash and PSRAM, the notes of the bench, the project names of the images on it, and the `status` of its console if it runs Tet.
- **A person's word**, where the bench does not say, such as which Logic: read it on the board, then `node run.mjs confirm <mac> <type>`.

**Boards plugged in here**, without benchd, are named in the file `$TET_BOARDS_MAP`; a type that it does not have is looked for on the bench:

```json
{
  "boards": {
    "semaphore": ["02:00:00:00:00:A1", "02:00:00:00:00:A2"],
    "s3-root": { "socket": "9-8", "mac": "02:00:00:00:00:B1" },
    "rg_box": { "id": "usb-Silicon_Labs_CP2102_USB_to_UART_Bridge_Controller_0001-if00-port0", "mac": "02:00:00:00:00:C1" }
  },
  "never": ["02:00:00:00:00:D1"]
}
```

- **A string**: the serial of the chip's own USB, its MAC. Only a `semaphore` has its console there; every other type is plugged in at its
  UART's bridge, but a `robodeck` built with `TET_BUILD_USB=robodeck`, for its USB-C port.
- **`id`**: the name in `/dev/serial/by-id` of a bridge. Two bridges of a kind can share one; then it is refused, and `socket` is needed.
- **`socket`**: where it is plugged in, as `run.mjs ports` prints; it stays while the board is in the same socket of the hub.
- **`mac`**: of the chip, required beside `id` and `socket`. Without it the board is read, refused, and its MAC printed.
- **`never`**: boards that no entry may name.

`ports.mjs` finds the port anew for each use, as its number changes. A port that another program has open is refused, as is a board whose chip, flash,
PSRAM or MAC is not what the map says, or that runs another type's Tet, before anything is erased. No lease ends such a run.

A flash that holds anything but Tet is copied first and compared with the board, into `~/.local/state/tet-boards/flashes` with the command that puts
it back (`$TET_BOARDS_KEPT`). Only builds with the bench's power are written, and a board that says more than 2 dBm fails the part.

**A run passes when** every part ends without `failed`, and:

- **Boots**: one `TET READY` at 2 dBm or less, then no other restart for ten seconds; the failure log empty.
- **Memory**: at least 60 KB free without a game and 30 KB in one block; in a game never under 20 KB, and 12 KB in one block.
- **Keeps**: the colour and marking, and being the root, through a reset; in a game, each player's counts and the root's session.
- **Page and consoles agree** after each step: the shared value, each device's counts, the pause, the link each device got.
- **In time**: a device joins within 2 minutes, a start, a pause or a storm reaches all within 1.
- **By hand**, with `TET_BOARDS_HANDS=1`: every button does what the game says, every screen shows it, as the terminal asks, and a card is read.

`node dry-run.mjs` plays the same parts on simulated boards: the firmware's node over Schwi behind its console (`simulated/boards.cpp`), with a
simulated `benchd` and `esptool`. It needs `$TET_BOARDS_SIMULATED`, the module that `simulated/CMakeLists.txt` builds with Emscripten.
With `TET_BOARDS_PLUGGED=1` its boards are plugged in as a map says, without a bench. `node --test identify.test.mjs ports.test.mjs` tests which board is taken for which.

## rg_box

```sh
source "$IDF_PATH/export.sh"
idf.py -C devices/rg_box -B ~/.cache/rg-box-bench -DTET_BENCH=ON build
```

See [RG box display and input](../docs/devices.md) for the screen format,
adapter example, native status bar, game-owned main/popup panels, pin mapping, reader workflows,
audio cues and hardware validation limits.
