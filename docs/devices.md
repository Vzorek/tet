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

### `logic-v2.0` and `logic-v2.1`

RoboticsBrno's Logic, versions 2.0 and 2.1: an ESP32-S3, ten buttons in two crosses, two strips of LEDs, and a buzzer. Tet uses the buttons, the strips and the buzzer. The two versions are two device types, each with its firmware folder, `devices/logic-v2.0` and `devices/logic-v2.1`, because their buttons are on other pins. The firmware is one: `devices/logic/firmware`, built with the folder's `main/pins.hpp`, the only file that differs. A game names both at once as the family `logic` ([screens](screens.md#the-logic-boards)).

- **Root**: partial.
- **Events**: `left_up`, `left_down`, `left_left`, `left_right`, `left_enter`, and the same with `right_`: a press of the button.
- **Readings**: each button by its name, 1 while it is held.
- **Screen**: [a colour for each LED](screens.md#the-logic-boards), or for a whole strip: the 5 LEDs on top, and the 10×10. LEDs are dimmed to an eighth. A hard error turns the top strip red and sounds one long low tone. When the organizer looks for it, both flash white and it chirps three times.
- **Sound**: the RG box's five [cues](screens.md#the-logic-boards), as short tones, or tones of the adapter's own.
- **Console**: at the USB port of the USB-UART bridge.

The pins come from RoboticsBrno's Logic_library and their KiCad files in RB3205-Logic. Both versions are drawn in that repo's `hardware/v2.0` folder: its silkscreen reads `Logic v2.0` up to February 2024 and `Logic v2.1` from 96069f5 (March 2024) on. Logic_library knows only 2.0 and chooses the version when it is built, not by detecting the board.

- **`logic-v2.0`** (`devices/logic-v2.0/main/pins.hpp`): Logic_library's 2.0 platform, the same as the board drawn in February 2023 (57f25ba). Buttons, as up, down, left, right, enter: left 47, 7, 1, 6, 5, right 8, 14, 10, 4, 9. Snake has been played on a board with these pins.
- **`logic-v2.1`** (`devices/logic-v2.1/main/pins.hpp`): the latest drawing, e6defc8 (September 2024). Buttons: left 9, 39, 15, 18, 17, right 40, 48, 47, 16, 41. The first v2.1 drawing, 96069f5 (March 2024), has other buttons (the right cross on 8, 48, 47, 4, 10, the left up on 9); no source says it was made, and Tet does not support it. Taken, as on v2.0, to have buttons to ground with no resistor of their own. Never run on a board.
- **Both**: the 10×10 on GPIO 45, the 5 LEDs on GPIO 46, their power on GPIO 0 (high: on), the buzzer on GPIO 21. These are the same in every v2 drawing.
- **Buzzer**: on both, the net PIEZO goes from the ESP32-S3-WROOM's pad 23 (IO21) to the gate of an N-MOSFET (Q6, a 2N7002, LCSC C8545, with 100 kΩ to ground) that switches the piezo from 5 V. Nothing else uses the pin, and GPIO 0 does not switch the piezo's 5 V.
  - **v2.1**: a Murata PKLCS1212E4001-R1 (BZ1; LCSC C113159 in the board's BOM from June 2023 on): a passive SMD piezo, driven from outside, resonant at 4 kHz. The cues are tuned around 4 kHz for it.
  - **v2.0**: the board in RoboticsBrno's photos (date code 230227) has a round 12 mm through-hole part with two leads 7.62 mm apart and a `+` mark, the footprint `my_library:PIEZO`. No BOM of that time names it. The changelog of v2.0 calls it a piezo that plays tones, and Logic_library drives it with tones of any frequency, so it is taken to be passive; its type and resonance are not known. The cues are the same as on v2.1 and may be quieter on it.
  - Tet drives both as Logic_library does: LEDC timer 0 and channel 0, 10 bits, half duty for a tone (`devices/logic/firmware/buzzer.hpp`). Tones are timed by an esp_timer, so no render waits for a sound. It draws little next to the LEDs. The buzzer has not run on a board.

### `robodeck`

RoboticsBrno's RoboDeck, from RoboCamp 2026: a Saturn board (ESP32-S3) and a 64×64 RGB LED panel, driven by an RP2350 board that the Saturn sends frames to. What it is, with sources: [`devices/robodeck/HARDWARE.md`](../devices/robodeck/HARDWARE.md). Never run on a deck yet.

- **Root**: partial.
- **Events**: `boot`, the Saturn's BOOT button; `up`, `down`, `left`, `right`, a D-pad module on PMOD 2 (GPIO 2, 10, 42, 40, in that order).
- **Readings**: each button by its name, 1 while it is held.
- **Screen**: [a picture of up to 16 colours](screens.md#the-robodeck) on the 64×64 panel, dimmed to half. A hard error darkens it but for a red frame. When the organizer looks for it, a white frame flashes over the picture, and the Saturn's RGB LED.
- **Console**: at the micro-USB port (its USB-UART bridge), not the USB-C.
- **Options** (`idf.py menuconfig`, "RoboDeck"): without the D-pad, for a PMOD 2 that holds another module; a panel mounted turned by 180°.
- **Unverified**: the frame format and pins are those of RoboticsBrno's KiCad files and the Jaculus library their camp used; the D-pad's directions are their lesson's; the panel's current at the chosen brightness is not measured.
- **Not used**: the piezo, joystick and RFID modules, whose pins depend on how they are plugged in.
- **Choices still open**: the picture as a palette and runs, not text or a font, so that a render stays short and drawing stays in the game's JavaScript as on the Logic boards; half brightness, as the panel runs from USB; the console on UART0 as on the Logic boards, so that it survives a program that breaks the chip's own USB; frames sent to the RP2350 as the Jaculus library sends them, the one way known to have worked at the camp.

## Building

Needs ESP-IDF 6.1.

```sh
source "$IDF_PATH/export.sh"
idf.py -C devices/semaphore -B ~/.cache/semaphore build
idf.py -C devices/semaphore -B ~/.cache/semaphore -p /dev/ttyACM0 flash
```

`devices/logic-v2.0`, `devices/logic-v2.1` and `devices/robodeck` are built and flashed the same way.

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
  device says `TET NVS <error>: erased` and has to be given its root setting and class again.
- **A full failure log** overwrites its oldest records and counts them ([storage](storage.md#partitions)).

## One of them is the root

A game needs a *root*: the device at the organizer's computer. Any device can be one, but only an `s3-root` can run a game with a [full root](state.md#settings). On its [console](console.md), send `root 1` and then restart it. `root 0` makes it an ordinary device again.

## Trying on boards

The `*_bench_test.py` in `devices/` play games on a `semaphore` and an `s3-root`, under `benchd lease`, and erase them. [How to start them](../devices/README.md).

## See

- [Porting](porting.md): another type of device.
- [Storage](storage.md): the partitions.
- [Console](console.md): talking to a device.
