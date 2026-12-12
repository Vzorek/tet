# Devices

The types of devices, and how to put Tet on them.

Each type has a folder of its name in `devices/`.

## Types

### `semaphore`

An ESP32-C3 board with lamps, which flash when the organizer looks for it, and two buttons: SW1 at GPIO 1 and SW2 at GPIO 0, to ground when pressed (the pins of the board's own firmware, SemiSemafor). Both held as it starts make it the [root](#one-of-them-is-the-root).

- **Root**: partial.
- **Events**: for each button, by `sw1_` or `sw2_` and its gesture: `pressed`, `released`, `clicked`, `double_clicked`, `hold_started` and `hold_ended`; `both_clicked`, a click of both at once; `tap` and `light`, which come from the [console](console.md).
- **Readings**: `sw1` and `sw2`, 0 released, 1 pressed, 2 held past half a second; `battery`, set from the console.
- **Screen**: prints what it would show.
- **Console**: over USB.

### `s3-root`

An ESP32-S3 board with 16 MB of flash and 8 MB of PSRAM (N16R8).

- **Root**: partial or full.
- Otherwise like `semaphore`, but without its two buttons. The console is at the board's UART connector.

### `rg_box`

The box of the routing game: ESP32, a 320×240 touch screen, a card reader, a speaker.

- **Root**: partial.
- **Events**: `primary`, `secondary` and `back`, its buttons on the screen; `tick`, once a second; `tap` and `light`, only from the console.
- **Readings**: `card`, `audio`.
- **Screen**: [text, or JSON](screens.md#the-rg-box), under a bar with the state of the game.
- **Name**: tap the bar and type one, up to 12 letters, digits, `-` or `_`. A setup can then give the box values by its name.
- **Console**: over UART.

### `logic2`

RoboticsBrno's Logic, versions 2.0 and 2.1: an ESP32-S3, ten buttons in two crosses, and two strips of LEDs. Tet uses only the buttons and the strips.

- **Root**: partial.
- **Events**: `left_up`, `left_down`, `left_left`, `left_right`, `left_enter`, and the same with `right_`: a press of the button.
- **Readings**: each button by its name, 1 while it is held.
- **Screen**: [a colour for each LED](screens.md#the-logic-board), or for a whole strip: the 5 LEDs on top, and the 10×10. LEDs are dimmed to an eighth. A hard error turns the top strip red. When the organizer looks for it, both flash white.
- **Console**: at the USB port of the USB-UART bridge.
- **Pins**: those of version 2.0, in `devices/logic2/main/hardware.hpp`. Version 2.1 is taken to have the same; this is not checked.

## Building

Needs ESP-IDF 6.1.

```sh
source "$IDF_PATH/export.sh"
idf.py -C devices/semaphore -B ~/.cache/semaphore build
idf.py -C devices/semaphore -B ~/.cache/semaphore -p /dev/ttyACM0 flash
```

`devices/logic2` is built and flashed the same way.

Or, without ESP-IDF, from the [flasher](flasher.md) page: it has the firmware of every push, at full radio power.

### Radio power

A plain build is for games: the radio transmits at 20 dBm, all that is legal. For a table full of boards, the bench builds with
`-DTET_BENCH=ON` in a build directory of its own: `common/bench.defaults` then goes over the device's `sdkconfig.defaults`, the
radio starts at 10 dBm and `common/radio_power.hpp` sets 2 dBm. The bench's hub cannot power several boards at full power, and
low power keeps a few boards on a table from all hearing each other at the strength of a field.

`common/power.cmake` keeps the `sdkconfig` in the build directory, not in the device's folder, and fails a build whose `sdkconfig`
does not match the choice: an `sdkconfig` keeps the power it was made with, so a directory once built for the bench stays one.
Every device says its power in `TET READY ... radio=<dBm>` and in `status` ([console](console.md#status)); the bench scripts
flash only bench builds and count a board that boots at more than 2 dBm as a failure (`devices/bench.py`).

The `hear` filter of the [console](console.md#for-tests), which makes a board deaf to all but some others, is kept in RAM
only: a restart or a new image hears everyone again, so no board carries the bench's filter into a game.

All devices of a field need the same version of Tet.

## Recovery

Every device recovers the same way (`devices/common/recovery.hpp`):

- **An exception that reaches the main loop** is printed as `TET FAIL <reason>` and stops the game on the device with the hard
  error `Internal`, or `Memory` for a failed allocation (`std::bad_alloc`), until a new session; the failure log keeps it. Not a
  restart: such an exception is most often a mistake that the same input makes again, and the journal's replay after a restart
  would make it again, a loop of restarts that shows nothing.
- **A failed allocation elsewhere**, such as the Wi-Fi driver's buffers in a burst of frames, is the allocating code's to handle;
  most retry by themselves. Only an allocation by Tet's own code, which throws `std::bad_alloc`, is the hard error `Memory`.
- **A hang**: the main task feeds the task watchdog once a pass. Without that for 30 s (`CONFIG_ESP_TASK_WDT_TIMEOUT_S`), the
  watchdog restarts the device (`CONFIG_ESP_TASK_WDT_PANIC`), and the journal replays at boot. `wipe` leaves the watchdog
  before it erases, since erasing a large journal takes longer.
- **NVS that cannot be read** (no free page, or a newer format) is erased and set up again at boot, as ESP-IDF's examples do; the
  device says `TET NVS <error>: erased` and has to be made the root and given its class again.
- **A full failure log** overwrites its oldest records and counts them ([storage](storage.md#partitions)).

## One of them is the root

A game needs a *root*: the device at the organizer's computer. Any device can be one, but only an `s3-root` can run a game with a [full root](state.md#settings). There are three ways to make one:

- **Connect it to the [admin page](admin.md).** The page asks, and makes it the root at once, without a restart.
- **Hold its buttons** for 3 seconds, beginning within 10 seconds of switching it on. Later presses are the game's only.
- **On its [console](console.md)**: `root 1 now`; or `root 1`, which counts from the next restart.

| Type | Buttons that make it the root | How it shows that it is the root |
| --- | --- | --- |
| `semaphore` | both buttons, SW1 and SW2, also held while switching on | all lamps glow dim blue |
| `s3-root` | BOOT, at GPIO 0, pressed after switching on: held while switching on, it starts the chip's loader instead | its LED glows dim blue |
| `logic2` | both middle buttons, `left_enter` and `right_enter`, also held while switching on | the top strip is blue in place of the game's |
| `rg_box` | a finger anywhere on the screen | the bar on top is orange and its name begins with ROOT |

The indication stays as long as the device is the root, and no game can hide it; only a hard error and the organizer's blink go over it. As a device becomes the root, it flashes: blue on the lamps, LED and strips, ROOT in the bar of an `rg_box`. Held on a device that is the root already, the buttons only flash.

`semaphore` reads its buttons in the firmware as `Switches`, and `s3-root` as `root_button`, in their `main.cpp`.

### The semaphore's buttons

The gestures come from the bricks `buttons` component (its `docs/gestures.md`), a port of the button library of the tet-jaculus firmware. It debounces each button for 20 ms. A press held past 500 ms is a hold; a release not followed by a second press within 200 ms is a click; a second press makes a double click instead. A click waits 300 ms for the other button's, to become `both_clicked` in place of the two, so a click reaches the game about 300 ms after its release. Its events pass through a bricks event loop that the main loop runs, so the game takes them on the main loop's task.

A button held while switching on is no press until it is let go. A gesture that begins within the first 10 seconds, when both buttons may be making the device the root, is not the game's; the root's buttons see the buttons' debounced levels, holds from switching on included.

Unfinished: `bricks.commit` still names a bricks commit without the `buttons` component, so the semaphore builds only with `BRICKS_DIR` set to a bricks checkout that has it ([development](development.md)), and its `main/idf_component.yml` does not list it yet. Moving the pin adds it there.

### Falling back

The buttons and the page only make a root. A device that was the root when it was switched off listens first as it boots: for 5 seconds, two of a root's advertisements (`root_listen_ms`, `RootListen` in `root_role.hpp`), it plays as an ordinary device. If another root advertised itself meanwhile, it stays an ordinary device, also after the next restart; if none did, it is the root again and goes on with its game. `root 1` and its restart skip the listening once. Nothing settles two roots that meet later: each shows that it is the root, and the organizer makes one of them an ordinary device by hand (`root 0` and a restart).

### What it keeps

A root has a journal of its own, the `tet_root_journal` partition, apart from the device's `tet_journal` ([storage](storage.md#partitions)). An ordinary device leaves the root's journal as it was, unused; a device that becomes the root begins it anew, unless it was the root at boot and only listening, and leaves its own journal as it was. The library, the class, the name and the failure log stay.

A new root holds no session. It numbers its first session above the last command it knew of as an ordinary device, and above every command of another root that it hears, so that devices that followed the other root follow it (`Device::floor`). It plays no session of another root.

## Trying on boards

The `*_bench_test.py` in `devices/` play games on a `semaphore` and an `s3-root`, under `benchd lease`, and erase them. [How to start them](../devices/README.md).

## See

- [Porting](porting.md): another type of device.
- [Storage](storage.md): the partitions.
- [Console](console.md): talking to a device.
