# RoboDeck hardware

The RoboDeck is the product of RoboticsBrno's RoboCamp 2026: a Saturn board (ESP32-S3), an RP-HUB75 display board
(RP2350) and a 64×64 RGB HUB75 LED panel, in a wooden frame. It is modular: further inputs and outputs are PMOD modules
plugged into the Saturn. Everything here comes from RoboticsBrno's repositories (and the Jaculus libraries their camp
documentation uses), read at the commits given. On a deck, Tet's firmware boots, plays over the radio and draws on the panel the right way up;
its buttons were not pressed yet, and nothing here was measured.

## Sources

| Short name | Where | Commit |
| --- | --- | --- |
| RoboCamp-2026 | <https://github.com/RoboticsBrno/RoboCamp-2026> (site <https://2026.robotickytabor.cz>) | 41fde7635fcdd596af02e94477ed4d148373f614 |
| Saturn | <https://github.com/RoboticsBrno/Saturn> (KiCad: `saturn.kicad_sch`, `saturn.kicad_pcb`, `jlc/bom.csv`) | 7022b0c4d0762adff2454765b0a96ca14a7ddb7f |
| RP-HUB75 | <https://github.com/RoboticsBrno/RP-HUB75> (`README.md`, `docs/protocol*.md`, `sw/fw/src/`) | 51619472cd8629eb0d4e48a0f695a8d45eff0498 |
| RB00-pmod-gadgets | <https://github.com/RoboticsBrno/RB00-pmod-gadgets> (site <https://pmod.robotikabrno.cz>) | 8582ec68964f1247e59afa5c5fd9da9d38137450 |
| robotickytabor.cz | <https://github.com/RoboticsBrno/robotickytabor.cz> (`_camps/2026.html`) | not recorded |
| Jaculus-libraries | <https://github.com/jaculus-org/Jaculus-libraries> (`saturn/src/index.ts`, `rphub75/src/index.ts`) | 870fb7e84758243501011988ceb128faa6fb3454 |
| Jaculus-esp32 | <https://github.com/jaculus-org/Jaculus-esp32> (`main/espFeatures/spiFeature.h`) | fcb1a07469876777cf5134bdbdd8c755b902044e |

The RoboCamp-2026 lessons program the deck with the Jaculus packages `saturn` and `rphub75` (lesson 1, lesson 3); those
packages are the only working host-side code for the display link found.

## Revisions

- **Saturn**: the pinout picture (`RoboCamp-2026 docs/lekce/assets/pinout.png`) shows "Saturn v1.1.0". Its
  `CHANGELOG.md` lists only one change from the version before: surface-mount PMOD jumper headers and XH connectors.
  Whether any pin differs in the earlier version is unknown; its files were not looked at.
- **RP-HUB75**: one revision in the repository; versions unknown.
- **Panel**: model, maker and scan rate unknown; the RP-HUB75 pinout has an E line, as 64-row panels use.

## Saturn (controller board)

- **Chip**: ESP32-S3, module ESP32-S3-WROOM-1-N16R8 (`jlc/bom.csv`, LCSC C2913202): 16 MB flash, 8 MB octal PSRAM.
- **USB**: a USB-C at the ESP32-S3's own USB (GPIO 19, 20), and a micro-USB through a CP2102N bridge to UART0 (GPIO 43
  TX, 44 RX) with auto-reset into the bootloader (transistors on EN and GPIO 0). RoboCamp-2026's FAQ advises the micro-USB
  when a program has broken the ESP32's own USB. Tet's console is the micro-USB one; a build with `usb-console.defaults`
  (`-DSDKCONFIG_DEFAULTS="sdkconfig.defaults;usb-console.defaults"`) has it at the USB-C.
- **Power**: 5 V from either USB; a 3.3 V regulator (SGM2212-3.3), "+3V3 current limit: 800mA total" on the silkscreen.
  No battery, no battery measurement found.
- **Buttons**: BOOT on GPIO 0 (to ground when pressed, 10k pull-up R1, 100 nF), EN (reset). No other button on the board.
- **RGB LED**: one WS2812B on GPIO 48 (`SaturnPins.ILED`).
- **LED strip connector**: a 3-pin XH (GND, data, +5 V) driven from GPIO 46 through a transistor (`SaturnPins.ILEDConnector`).
- **Display link**: a 10-pin XH (J6) to the RP-HUB75, through 100 Ω resistor packs:

  | J6 pin | Signal | ESP32-S3 |
  | ---: | --- | --- |
  | 1, 8 | GND | |
  | 2, 3 | 5 V (through a ferrite bead) | |
  | 4 | D0 | GPIO 38 |
  | 5 | D1 | GPIO 39 |
  | 6 | D2 | GPIO 41 |
  | 7 | D3 | GPIO 45 (10k pull-down; a strapping pin) |
  | 9 | CS | GPIO 1 (10k pull-up) |
  | 10 | CK | GPIO 3 (10k pull-down; a strapping pin) |

  The same GPIOs are `SaturnPins.Display` in Jaculus-libraries.
- **PMOD 1**: pins 1 to 4 GPIO 4, 5, 15, 16; supply 3.3 V or 5 V by jumper JP3 (the camp set 3.3 V).
- **PMOD 2**: pins 1 to 4 GPIO 2, 10, 42, 40; supply by jumper JP2.
- **PMOD 3** (12-pin): pins 1 to 8 GPIO 6, 8, 47, 12, 7, 9, 11, 13; supply by jumper JP1.
- **I2C (µŠup) connectors**: A SDA GPIO 18, SCL GPIO 17; B SDA GPIO 14, SCL GPIO 21. Unused: GPIO 35, 36, 37.

The PMOD pin numbers are those of the pinout picture and `SaturnPins`; the schematic's net names number PMOD 1 and 2 the
other way round (its `PMOD1_IO4` is GPIO 4).

## RP-HUB75 (display board) and panel

- **Chip**: RP2350. It drives the panel on its GPIO 0 to 13 (R1, G1, B1, R2, G2, B2, E, A to D, CLK, LAT, OE) and takes
  the link on GPIO 19 to 24 (D0 to D3, CS, CK). A debug LED on GPIO 18. Its own USB is a second way to send frames
  (`sw/rawd`), when its firmware is built for it.
- **Link protocol** (`sw/fw/src/proto.h`, `recv.c`, `qrx.pio`, `entry.c`): the RP2350 is a receive-only QSPI slave. It
  samples 4 data lines on each rising clock edge while CS is low, low nibble first, and drops a transaction's last bytes
  if they are not a whole 4. A frame is a 16-word sync sequence (`disp_sync_seq`, 32 bytes, little-endian words), an
  8-byte `disp_mode` (magic `0xfb`, flags, format, brightness, width as a little-endian 16-bit number, 2 bytes padding),
  then the pixels: width × 64 pixels, row-major. Formats accepted: RGB565, RGB888, RGBX8888, NV12. Frames are at most
  65,535 bytes. It shows the last whole frame until the next. Gamma correction (each value squared) is on unless flag 1
  is set. The `brightness` field is not read anywhere in that firmware.
- **The protocol documents** in `docs/protocol*.md` (command codes 0x01, 0x10, 0x20 with a length) describe another
  design; neither the firmware nor the Jaculus library uses it.
- **As Jaculus-libraries' rphub75 sends** (`Display.show`): SPI2 with the four data pins, mode 0, 20 MHz, least
  significant bit first, half duplex, QIO; the sync sequence, the mode (RGB888, brightness 127, width 64) and the
  12,288-byte frame, each its own transfer, which Jaculus-esp32 splits into transactions of at most 4092 bytes with CS
  driven as a GPIO. Pixel (x, y) of the deck's picture is byte 3 × (bx + 64 × by) with bx = y, by = 63 − x; with
  `createSaturn(true)`, for a panel mounted the other way, bx = 63 − y, by = x.
- **Power**: the panel is powered from the RP-HUB75 board by a cable (lesson "Spojení"), which takes 5 V from the
  Saturn's J6, so from USB. The panel's current at full white is unknown.

## Inputs, sound and cards: modules

The base deck has only BOOT and EN. RoboticsBrno's PMOD modules (RB00-pmod-gadgets, documented in RoboCamp-2026
`docs/moduly/`) add the rest; none is part of the deck as built at the camp, and none was seen on a device:

- **DPad**: four switches to ground, each with a 10k pull-up to the PMOD's supply and 1 µF across it, on the PMOD's
  pins 1 to 4. RoboCamp-2026 lesson 4.5 uses it on PMOD 1 as up, down, left, right on pins 1 to 4; which switch on the
  module is which direction was not checked. On the deck it was tested with, it sits in PMOD 2, so the firmware reads up, down,
  left, right on GPIO 2, 10, 42, 40 (`Pins::dpad` in `main/hardware.hpp`), as a bricks `buttons::GpioGroup<4>` whose
  `Group<4>` makes each button's gestures and the D-pad's chord, as a Logic board's cross does. None is a strapping pin of
  the S3 (0, 3, 45, 46), and nothing else in the firmware uses them.
- **Joystick**: two axes on pins 1 and 2 (ADC), its button on pin 4.
- **Piezo**: a passive piezo through 330 Ω. Its schematic has the signal on its connector's pin 3 and ground on pin 2;
  the lesson's example uses `SaturnPins.Pmod1.Pin1`. Which Saturn pin it reaches is therefore unknown.
- **RFID**: an RC522 over SPI on a PMOD (lesson: SCK pin 1, MISO pin 2, MOSI pin 3, CS pin 4).
- Also a 5-way switch, gyro (MPU6050), IR, RTC, encoder, photoresistor, thermometer.

## Unknown

- The Saturn version before v1.1.0, and whether decks of the camp carry it.
- The panel's model and its current; a safe brightness over USB.
- Which firmware the camp's RP-HUB75 boards carry (QSPI or USB input).
- The DPad's switch-to-direction order; the piezo's Saturn pin.
- No SD card, speaker, battery or card reader is on the base deck.
