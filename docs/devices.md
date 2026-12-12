# Devices

The types of devices, and how to put Tet on them.

Each type has a folder of its name in `devices/`.

## Types

### `semaphore`

An ESP32-C3 board with lamps, which flash when the organizer looks for it.

- **Root**: partial.
- **Events**: `tap` and `light`, which come from the [console](console.md).
- **Readings**: `button` and `battery`, set from the console.
- **Screen**: prints what it would show.
- **Console**: over USB.

### `s3-root`

An ESP32-S3 board with 16 MB of flash and 8 MB of PSRAM (N16R8).

- **Root**: partial or full.
- Otherwise like `semaphore`. The console is at the board's UART connector.

### `rg_box`

The box of the routing game: ESP32, a 320×240 touch screen, a card reader, a speaker.

- **Root**: partial.
- **Events**: `primary`, `secondary` and `back`, its buttons on the screen; `tick`, once a second; `tap` and `light`, only from the console.
- **Readings**: `card`, `audio`.
- **Screen**: [text, or JSON](screens.md#the-rg-box), under a bar with the state of the game.
- **Name**: tap the bar and type one, up to 12 letters, digits, `-` or `_`. A setup can then give the box values by its name.
- **Console**: over UART.

## Building

Needs ESP-IDF 6.1.

```sh
source "$IDF_PATH/export.sh"
idf.py -C devices/semaphore build
idf.py -C devices/semaphore -p /dev/ttyACM0 flash
```

Or, without ESP-IDF, from the [flasher](flasher.md) page: it has the firmware of every push, at full radio power.

NOTE: a firmware built this way has a weak radio, for a table full of devices. For play, add `-DSDKCONFIG_DEFAULTS="sdkconfig.defaults;../common/field.defaults"` to the first build.

All devices of a field need the same version of Tet.

## One of them is the root

A game needs a *root*: the device at the organizer's computer. Any device can be one, but only an `s3-root` can run a game with a [full root](state.md#settings). On its [console](console.md), send `root 1` and then restart it. `root 0` makes it an ordinary device again.

## Trying on boards

The `*_bench_test.py` in `devices/` play games on a `semaphore` and an `s3-root`, under `benchd lease`, and erase them. [How to start them](../devices/README.md).

## See

- [Porting](porting.md): another type of device.
- [Storage](storage.md): the partitions.
- [Console](console.md): talking to a device.
