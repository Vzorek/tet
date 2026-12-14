# Devices

The types of devices, and how to put Tet on them.

Each type has a folder of its name in `devices/`.

## Types

### `semaphore`

An ESP32-C3 board with lamps, which flash when the organizer looks for it, and two buttons: SW1 at GPIO 1 and SW2 at GPIO 0, to ground when pressed (the pins of the board's own firmware, SemiSemafor). Both held as it starts make it the [root](#one-of-them-is-the-root).

- **Root**: partial; full as the gateway of a root on a computer ([gateway mode](#gateway-mode)).
- **Events**: for each button, by `sw1_` or `sw2_` and its gesture: `pressed`, `released`, `clicked`, `double_clicked`, `hold_started` and `hold_ended`; `chord`, a click of both at once, with the [parameter](screens.md#parameters) `buttons`, their mask: 1 SW1, 2 SW2, so always 3; `tap` and `light`, which come from the [console](console.md).
- **Readings**: `sw1` and `sw2`, 0 released, 1 pressed, 2 held past half a second; `battery`, set from the console.
- **Screen**: [a colour for each of its 12 LEDs](screens.md#the-semaphore), dimmed to an eighth; what it would show is also printed on the console, and plain text only printed. On the root, all 12 glow dim blue in place of the game's colours; a hard error turns them red, over the root's glow; when the organizer looks for it, they flash white over both. The firmware drives them with Espressif's `led_strip` component over the RMT (`devices/semaphore/main/lamps.hpp`), with its own WS2812 timing; the s3-root's and the RoboDeck's LED go through the same component (`devices/common/blink_leds.hpp`).
- **Console**: over USB.

### `s3-root`

An ESP32-S3 board with 16 MB of flash and 8 MB of PSRAM (N16R8).

- **Root**: partial or full; full also as the gateway of a root on a computer ([gateway mode](#gateway-mode)).
- Otherwise like `semaphore`, but without its two buttons, and its screen only printed: its one LED shows the root, and when the organizer looks for it. The console is at the board's UART connector.

### `rg_box`

The box of the routing game: ESP32, a 320×240 touch screen, a card reader, a speaker.

- **Root**: partial; full as the gateway of a root on a computer ([gateway mode](#gateway-mode)).
- **Events**: `primary`, `secondary` and `back`, its buttons on the screen; `tick`, once a second; `tap` and `light`, only from the console.
- **Readings**: `card`, `audio`.
- **Screen**: [text, or JSON](screens.md#the-rg-box), under a bar with the state of the game.
- **Name**: tap the bar and type one, up to 12 letters, digits, `-` or `_`. A setup can then give the box values by its name.
- **Console**: over UART.
- **LVGL**: configured as in the routing game's box firmware, from its `lv_conf.h` in `devices/rg_box/main/`, which `CONFIG_LV_CONF_SKIP=n` in `sdkconfig.defaults` and the `main` include path in `CMakeLists.txt` bring in. The file decides over the `CONFIG_LV_` lines, copied from the same firmware: LVGL reads one only for what the file leaves undefined. Of its widgets only those the box creates are built: the label, button, keyboard, text area and the button matrix the keyboard is made of. Its other widgets, the simple and mono themes, flex and grid, observers, and every colour format but RGB565 are turned off; to use one, turn it on there. As in that firmware, LVGL runs on FreeRTOS, with a drawing task of its own, and takes its memory from the C library's heap, not a pool of its own. Like that firmware, it builds only the components `main` requires (`MINIMAL_BUILD`).
- **Fonts**: two of the routing box's Roboto Mono fonts, in `main/ui/fonts/` (`main/ui/fonts.hpp`; their sources and licences in [`LICENSES.md`](../devices/rg_box/main/ui/fonts/LICENSES.md)): 25 px for titles, 15 px for the bar, bodies, buttons and the name dialog. The keyboard and its text area keep LVGL's Montserrat 14, which has the keyboard's symbols.

### `logic-v2.0` and `logic-v2.1`

RoboticsBrno's Logic, versions 2.0 and 2.1: an ESP32-S3, ten buttons in two crosses, two strips of LEDs, and a buzzer. Tet uses the buttons, the strips and the buzzer. The two versions are two device types, each with its firmware folder, `devices/logic-v2.0` and `devices/logic-v2.1`, because their buttons are on other pins. The firmware is one: `devices/logic/firmware`, built with the folder's `main/pins.hpp`, the only file that differs. A game names both at once as the family `logic` ([screens](screens.md#the-logic-boards)).

- **Root**: partial; full as the gateway of a root on a computer ([gateway mode](#gateway-mode)), at the 115200 baud of its
  USB-UART bridge.
- **Events**: each button, `left_up`, `left_down`, `left_left`, `left_right`, `left_enter` and the same with `right_`, makes `<button>_pressed`, `_released`, `_clicked`, `_double_clicked`, `_hold_started` and `_hold_ended`, as `left_up_pressed`. Clicks of two or more buttons of one cross together make one chord in place of their clicks, `left_chord` or `right_chord`, with the [parameter](screens.md#parameters) `buttons`: a bit for each button pressed, 1 up, 2 down, 4 left, 8 right, 16 enter. Up and down together are 3, all five 31. The two crosses never make one chord, so two players can share a board. A button held as the board starts makes nothing until it is let go and pressed again.
- **Readings**: each button by its name: 0 released, 1 pressed, 2 held past half a second.
- **Screen**: [a colour for each LED](screens.md#the-logic-boards), or for a whole strip: the 5 LEDs on top, and the 10×10. LEDs are dimmed to an eighth. The firmware sends the strips over the RMT (`devices/logic/firmware/strip.hpp`), its interrupt and encoder in IRAM (`CONFIG_RMT_TX_ISR_CACHE_SAFE`), so that a journal write to the flash does not cut a frame. A hard error turns the top strip red and sounds one long low tone. When the organizer looks for it, both flash white and it chirps three times.
- **Sound**: the RG box's five [cues](screens.md#the-logic-boards), as short tones, or tones of the adapter's own.
- **Console**: at the USB port of the USB-UART bridge.

The gestures come from the bricks `buttons` component, one `Group<5>` for each cross (`devices/logic/inputs.hpp` names every event, and gives a chord its mask; `hardware.hpp`). A press, a release and the start and end of a hold reach the game in the pass of the main loop that finds them, a double click at its second release, and a click 300 ms after its release, while it waits for a chord. A chord of all five buttons comes as soon as its last click is known, one of fewer 300 ms after its last release. Timings: a 20 ms debounce, a click let go within 200 ms, a hold past 500 ms, a second press within 200 ms of a release for a double click, and clicks within 50 ms of each other in one chord.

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

- **Root**: partial; also a gateway ([gateway mode](#gateway-mode)).
- **Events**: `boot`, a press of the Saturn's BOOT button. A D-pad module on PMOD 2 (GPIO 2, 10, 42, 40, in that order) is read as a Logic board's cross without its enter, through the bricks buttons component (`DPad` in `devices/robodeck/inputs.hpp`): each of its buttons, `up`, `down`, `left` and `right`, makes `<button>_pressed`, `_released`, `_clicked`, `_double_clicked`, `_hold_started` and `_hold_ended`, as `up_pressed`. Clicks of two or more of them together make one `chord` in place of their clicks, with the [parameter](screens.md#parameters) `buttons`: a bit for each button pressed, 1 up, 2 down, 4 left, 8 right, as on a Logic board. A D-pad button held as the deck starts makes nothing until it is let go and pressed again.
- **Readings**: `boot`, 1 while it is held; each D-pad button by its name: 0 released, 1 pressed, 2 held past half a second.
- **Screen**: [a picture of up to 16 colours](screens.md#the-robodeck) on the 64×64 panel, dimmed to half. A hard error darkens it but for a red frame. When the organizer looks for it, a white frame flashes over the picture, and the Saturn's RGB LED.
- **Console**: at the micro-USB port (its USB-UART bridge), not the USB-C.
- **Options** (`idf.py menuconfig`, "RoboDeck"): without the D-pad, for a PMOD 2 that holds another module; a panel mounted turned by 180°.
- **Unverified**: the frame format and pins are those of RoboticsBrno's KiCad files and the Jaculus library their camp used; the D-pad's directions are their lesson's; the panel's current at the chosen brightness is not measured.
- **Not used**: the piezo, joystick and RFID modules, whose pins depend on how they are plugged in.
- **Choices still open**: the picture as pixels of a palette, not text or a font, so that drawing stays in the game's JavaScript as on the Logic boards; half brightness, as the panel runs from USB; the console on UART0 as on the Logic boards, so that it survives a program that breaks the chip's own USB; frames sent to the RP2350 as the Jaculus library sends them, the one way known to have worked at the camp.

## Building

Needs ESP-IDF 6.1.

```sh
source "$IDF_PATH/export.sh"
idf.py -C devices/semaphore -B ~/.cache/semaphore build
idf.py -C devices/semaphore -B ~/.cache/semaphore -p /dev/ttyACM0 flash
```

`devices/logic-v2.0`, `devices/logic-v2.1` and `devices/robodeck` are built and flashed the same way.

Or, without ESP-IDF, from the [flasher](flasher.md) page: it has the firmware of every release, and of `main` when published by
hand, at full radio power.

### Size

Each firmware's image has to fit its app partition (`factory` in the device's `partitions.csv`); the build fails when it does
not, and prints how much is free. What keeps them small:

- **-Os**: every firmware but `s3-root`'s, with its 16 MB of flash, is built for size (`CONFIG_COMPILER_OPTIMIZATION_SIZE`).
  On the Xtensa chips (`rg_box`, `logic-v2.0`, `logic-v2.1`, `robodeck`), `main` is also compiled with
  `-mtext-section-literals` in its `CMakeLists.txt`: without it, `main.cpp`'s longest functions are too far from their
  literals to link.
- **Only ESP-NOW**: the radio is a Wi-Fi station that joins no network (`init_radio` in each `main.cpp`). No firmware starts
  a network interface (`esp_netif`), so lwIP is not linked, and each `sdkconfig.defaults` leaves out the soft-AP
  (`CONFIG_ESP_WIFI_SOFTAP_SUPPORT`) and WPA3 (`CONFIG_ESP_WIFI_ENABLE_WPA3_SAE`, `CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_STA`).
- **No error names**: ESP-IDF's table of error names is left out (`CONFIG_ESP_ERR_TO_NAME_LOOKUP`): `esp_err_to_name`
  says only `UNKNOWN ERROR`, so the firmware prints a code, or names the one it expects, itself.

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

## Colour and marking

Every device has a colour, 0 to 255, and a marking, 0 to 65535, as a card's persistent page has them
([cards](cards.md#which-card-is-what)): what is painted or stuck on it, such as a red box with the number 17. A setup can
then link it by them, as it links cards ([setups](setups.md#a-setup-file)), and the admin page shows them beside its
name in the list of devices, each that is not 0.

- **Defaults**: colour 0 and marking 0, until they are set. Colour 0 is white, an unpainted device: the card colours
  number the paints from 1 (the routing game's gray 1 to brown 9), and a white card is one without a colour. No setup
  row of devices may name colour 0 or marking 0 (`validate_setup`, the admin form and `tet build` refuse it), so a
  device that keeps its defaults is never linked by a colour or marking; it is linked by its MAC, its name or by hand.
  Cards are not so limited: a card's colour 0 is written on it like any other.
- **Set**: where its name is set. `marker <colour> <marking>` on the [console](console.md#marker-colour-marking) of
  every device; on the rg_box also its settings screen (tap the status bar), which has the name, the colour and the
  marking side by side, saved together (`devices/rg_box/main/ui.hpp`). `marker 0 0` sets the defaults back. Both are
  set together, as on a card's page.
- **Kept**: in NVS, key `marker` of the namespace `tet`, beside its class (`devices/common/marker_console.hpp`), so they
  stay across restarts and new firmware, and go with `wipe` only as NVS does.
- **Told**: in the device's advertisements and joins, after its name, always (`Replicator::set_marker`,
  `JoinFrame::marker`); the root lists them in `devices` ([console](console.md#devices-index)).
- **Matched**: a device takes the setup row of its MAC first, then that of its name, then the first row of its colour or
  marking (`Setup::device_row`).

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

A game needs a *root*: the device at the organizer's computer. Any device can be a partial root. A game with a [full root](state.md#settings) needs an `s3-root`, or a computer that runs the root itself with any device as its gateway ([on a computer](full-root.md#on-a-computer)). There are three ways to make one:

- **Connect it to the [admin page](admin.md).** The page asks, and makes it the root at once, without a restart.
- **Hold its buttons** for 3 seconds, beginning within 10 seconds of switching it on. Later presses are the game's only.
- **On its [console](console.md)**: `root 1 now`; or `root 1`, which counts from the next restart.

| Type | Buttons that make it the root | How it shows that it is the root |
| --- | --- | --- |
| `semaphore` | both buttons, SW1 and SW2, also held while switching on | all lamps glow dim blue |
| `s3-root` | BOOT, at GPIO 0, pressed after switching on: held while switching on, it starts the chip's loader instead | its LED glows dim blue |
| `logic-v2.0`, `logic-v2.1` | both middle buttons, `left_enter` and `right_enter` (each version's pins), also held while switching on | the top strip is blue in place of the game's |
| `robodeck` | BOOT, at GPIO 0, pressed after switching on: held while switching on, it starts the chip's loader instead | the panel's top row is blue over the game's picture, and its RGB LED glows dim blue |
| `rg_box` | a finger anywhere on the screen | the bar on top is orange and its name begins with ROOT |

The indication stays as long as the device is the root, and no game can hide it; only a hard error and the organizer's blink go over it. As a device becomes the root, it flashes: blue on the lamps, LED and strips, ROOT in the bar of an `rg_box`. Held on a device that is the root already, the buttons only flash.

`semaphore` reads its buttons in the firmware as `Switches` and `s3-root` as `root_button`, in their `main.cpp`; the Logic boards as their hardware's `enters_held`, `left_enter` and `right_enter` debounced, also since switching on; `robodeck` as its hardware's reading `boot`.

### The semaphore's buttons

The gestures come from the bricks `buttons` component (its `docs/gestures.md`), a port of the button library of the tet-jaculus firmware. It debounces each button for 20 ms. A press held past 500 ms is a hold; a release not followed by a second press within 200 ms is a click; a second press makes a double click instead. A click waits 300 ms for the other button's, to become `chord` in place of the two (bricks' `ChordClicked` of a `buttons::Group<2>`), so a click reaches the game about 300 ms after its release. Its events pass through a bricks event loop that the main loop runs, so the game takes them on the main loop's task.

A button held while switching on is no press until it is let go. A gesture that begins within the first 10 seconds, when both buttons may be making the device the root, is not the game's; the root's buttons see the buttons' debounced levels, holds from switching on included.


### Falling back

The buttons and the page only make a root. A device that was the root when it was switched off listens first as it boots: for 5 seconds, two of a root's advertisements (`root_listen_ms`, `RootListen` in `root_role.hpp`), it plays as an ordinary device. If another root advertised itself meanwhile, it stays an ordinary device, also after the next restart; if none did, it is the root again and goes on with its game. `root 1` and its restart skip the listening once. Nothing settles two roots that meet later: each shows that it is the root, and the organizer makes one of them an ordinary device by hand (`root 0` and a restart).

### What it keeps

A root has a journal of its own, the `tet_root_journal` partition, apart from the device's `tet_journal` ([storage](storage.md#partitions)). An ordinary device leaves the root's journal as it was, unused; a device that becomes the root begins it anew, unless it was the root at boot and only listening, and leaves its own journal as it was. The library, the class, the name and the failure log stay.

A new root holds no session. It numbers its first session above the last command it knew of as an ordinary device, and above every command of another root that it hears, so that devices that followed the other root follow it (`Device::floor`). It plays no session of another root.

Each type's `device.json` lists the roots it can be, in `"root"`: `"partial"`, `"full"` alone, and `"full-via-computer"` as the gateway of a root on a computer, which every type lists (`root_kinds` in `scripts/firmware.py`, `rootKinds` in `ts/analysis/device-types.ts`). A board's `status` says what it can be alone: `capability=partial` or `capability=full`. The admin page refuses to make a game with a full root ready on a partial root, and says what would do.

### Gateway mode

`gateway 1` on the console of any device stores it in NVS and restarts the board as a *gateway*: it runs no game and keeps no journal, and lends its radio to the root on the computer at its USB ([the gateway](console.md#the-gateway)). It boots with `TET READY <mac> root=0 gateway=1 ...`. `gateway 0` makes it an ordinary device again; `isolate`, `hear`, `loss`, `status` and `restart` work as before (`devices/common/gateway_mode.hpp`). When the organizer uses an ordinary device as the gateway of this computer ([the root](admin.md#the-root)), the page asks first; agreed, the computer sends the board `gateway 1` (`ComputerRoot` in `computer/computer_root.hpp`).

`gateway 2` makes it a gateway that *also plays* ([a gateway that plays](full-root.md#a-gateway-that-plays)): it boots as an ordinary device, with its game, journal and screen, under its own MAC, and carries the root's messages beside them (`gateway_mode::Play`, wired into each firmware's loop). It cannot be a root then: `root` is refused and its root buttons do nothing. Either gateway mode gives the board's mesh a second address, the root's identity: its MAC with the locally administered bit flipped.

## Trying on boards

The `*_bench_test.py` in `devices/` play games on a `semaphore` and an `s3-root`, under `benchd lease`, and erase them. [How to start them](../devices/README.md).

## See

- [Porting](porting.md): another type of device.
- [Storage](storage.md): the partitions.
- [Console](console.md): talking to a device.
