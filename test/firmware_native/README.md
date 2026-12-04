# Native Bayou ESP32-C3 test firmware

This fixture runs the generated partitioned game and the native replica, retry
scheduler, Disnet Flood over ESP-NOW, and Chronicler over real NOR. It reuses the
existing Tet log partition layout. Use it on test boards, with a test log.

Build with an activated ESP-IDF environment from the repository root.

```sh
npm ci --prefix tet/ts
IDF_COMPONENT_MANAGER=0 idf.py -C tet/test/firmware_native -B /tmp/tet-bayou-hw-build \
  -D SDKCONFIG=/tmp/tet-bayou-hw-build/sdkconfig build
```

Install the same image on four claimed test boards. The USB console accepts one
command per line. `status` displays the local MAC. Configure every board with `setup <origin> <mac0> <mac1> <mac2> <mac3>`,
using origins 0–3 and the same ordered MAC roster. Origin 0 is the commitment
authority and also participates as a player device. Setup is stored locally across reboot.

Run the complete physical scenario with the exact current lease paths:

```sh
python tet/test/firmware_native/four_board_test.py \
  --boards "$LAB_ROOT_CONSOLE" "$LAB_PLAYER1_CONSOLE" "$LAB_PLAYER2_CONSOLE" "$LAB_PLAYER3_CONSOLE" \
  --log-dir /tmp/tet-native-four-board
```

The four-board driver clears this fixture's setup and test log on each board.
It plays the generated resource game: all four player devices spend the single shared
resource, visit camp and unlock the factory while partitioned. The root commits
its purchase; reconnection must retain one purchase, reconcile three conflicts,
and preserve permanent unlocks. It then fills all 16 history slots, checks
capacity refusal, and reboots every board while the others are isolated.
A one-minute idle check follows. Inputs are driven through the serial console;
all replication uses actual ESP-NOW radio and all durability uses real flash.
Use `--idle-seconds 300` for a five-minute idle check. With `--survival`, the
driver also runs the generated survival fixture on each chip after stopping
radio traffic. This benchmark initializes the scoped player, submits eight
refuel/explore pairs with explicit inputs and deterministic random drops,
round-trips operation and commit packets through the codec, and verifies the
in-memory authority and mirror agree at full capacity. It records timings,
replica allocation and encoded payload size. These measurements cover local
execution and codec replay, while the resource-game scenario measures ESP-NOW
and NOR recovery.

The driver saves console logs and `report.json` and fails if a check fails.
It uses the exact current Benchd lease paths, including after resets. The older
`bench_test.py` scenario applies to the earlier two-member firmware; shared
console utilities are imported by the new four-board driver.

| Command | Action |
| --- | --- |
| `down`, `up` | Stop or start Wi-Fi and this board's Bayou send and receive paths. |
| `spend`, `visit`, `unlock` | Submit a generated game operation. |
| `duplicate <sequence>` | Retry one retained local operation with a fresh Flood sequence at the next available send interval. |
| `seal <timestamp>` | Persist and advertise a logical origin timestamp. |
| `commit` | Commit one eligible operation on the authority, at least 900 ms after receipt. |
| `checkpoint` | Write one complete recovery image inside the test log. |
| `status` | Read game state, replication progress, and measured memory counters. |
| `survival` | Run the generated survival fixture's local replay benchmark. |
| `reboot` | Restart the device and recover its test log. |
| `wipe` | Erase the test log and this fixture's setup key, then reboot. |

The fixture measures internal byte-capable heap high water both from before Wi-Fi
initialization and from after it. `runtime_peak` is the fixed fixture object,
main-task stack high-water usage, and peak heap consumed after radio setup.
`runtime_wifi_peak` includes heap consumed while initializing and using Wi-Fi.
Both are incremental figures. The ESP-IDF baseline, other static objects and
whole-device memory use have separate accounting. `radio_peak` measures the
largest outgoing ESP-NOW frame including the existing transport headers.

## Power-limited USB hubs

The fixture selects a 160 MHz CPU clock and caps runtime Wi-Fi TX power at
2 dBm (8 quarter-dBm units), the minimum supported by the installed ESP-IDF
6.1 API. It reads back that setting on each radio start and exposes
`cpu_mhz`, `tx_power_qdbm` and `radio_on` in status. The previous fixture already
requested 2 dBm; the CPU remains at 160 MHz as requested, with the quiet radio
lifecycle retained. The PHY initialization cap remains
10 dBm, the minimum allowed by its Kconfig setting.

Boot briefly starts Wi-Fi to initialize ESP-NOW, applies the TX cap before
application traffic, then stops Wi-Fi. Every boot, including journal recovery,
waits for `up` before enabling the radio. `down` stops Wi-Fi as well as gameplay
traffic. The driver starts radios one at a time with a half-second gap. Flash
boards sequentially, wait for each to return on its leased path and confirm its
quiet status before flashing another. Do not power-cycle the shared hub.

Modem sleep is disabled; the fixture does not assume ESP-NOW receive windows
remain compatible under sleep. Earlier test timings at 80 MHz are a distinct historical profile.
These settings reduce expected demand but do not measure USB current or prove a
prior reset was a brownout. A hub unable to supply the remaining aggregate
startup/radio demand still requires adequate power.

The [power-aware follow-up](../reports/large-review-2026-12-02/hardware-power-aware.json)
verified the earlier 80 MHz profile on three ESP32-C3 boards. Each passed the generated survival
workload, with 16-action submit/replay taking 18.442–18.445 ms and commit/replay
17.346–17.347 ms at 80 MHz. All three exchanged actual ESP-NOW traffic after
stop/start while preserving existing durable game state. Final Wi-Fi radios were
stopped and the lease released. A fresh four-board game and 300-second idle run
remain blocked because Benchd still advertises only three compatible boards.

## Physical validation

The four-board run on 2026-12-01 passed on four Benchd-leased ESP32-C3 v0.4
boards running ESP-IDF 6.1. All four accepted purchases while partitioned.
After the root committed its purchase on timeout, reconnection reconciled the
three earlier remote purchases without changing the committed prefix. Every
board retained the factory unlock and converged to one purchase, three rejected
purchases and eight visits. All 16 actions committed and recovered after reboot
with the other boards isolated. Duplicate delivery and refusal at full history
capacity also passed.

The measured maximum outgoing frame was 38 bytes, without fragmentation.
Peak `runtime_peak` was 11,392 bytes and peak `runtime_wifi_peak` was 49,700 bytes.
The 60-second idle check averaged 7.554 outgoing packets/second across all four
boards; free-heap decreases were 552, 1,068, 1,584 and 1,068 bytes. This test does
not establish behavior under sustained radio congestion. Two truncated USB
status replies required read-only retries; gameplay commands were not retried.
The driver completed successfully, radio traffic was stopped and lease 5 was
released. [Recorded results](results/2026-12-01-four-board.json) include final
states, the committed order, stage snapshots and the raw log location.

On 2026-12-01, two Benchd-leased ESP32-C3 v0.4 boards passed the complete scenario
with ESP-IDF 6.1 and this generated game. At full retained capacity, measurements
were 34 bytes for the largest radio frame, 11,008 bytes for `runtime_peak`, and
49,316 bytes for `runtime_wifi_peak`. Both replicas recovered all 16 committed
operations. The one-minute idle run averaged 1.245 packets/second across both
boards, with end-to-start free-heap differences of 516 and 1,068 bytes (within
the test's 2,000-byte tolerance). These are measured scenario results, not a
proof of a whole-firmware memory ceiling or of indefinite leak freedom.

The legacy three-board physical suite also passed all 70 checks, including
30% imposed packet loss and its deliberate crash/recovery case. The host run
passed 103 TypeScript/build tests and all 23 CTest suites. Both hardware leases
were released after testing.
