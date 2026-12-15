# Three-device mesh comparison

This experiment asks whether a real, low-power ESP32-C3 mesh and Schwi with ns-3 predict similar delivery and waiting times for direct and relayed exchanges. Both run the same 32-byte request/echo application in [probe.hpp](probe.hpp) and the pinned Disnet Mesh with Tet’s firmware queue and polling configuration. The echo represents a response requiring a return trip. There is no game package, Tet Node background traffic or application retransmission in this isolated test.

## Protocol

Three devices share channel 6. The physical experiment used three leased ESP32-C3s attached to the same bench host, at their installed positions. Their separations, orientation and ambient RF activity were unavailable. All reported the configured 2 dBm bench power. The simulator placed devices at x = 0, 1 and 2 m, kept all three active, and used Schwi’s ESP-NOW v2 MAC/PHY on channel 6 with 2 dBm, Friis loss and no added fading. The nominal geometry represents a strong-link bench rather than a reconstruction of board positions.

Each topology is a bidirectional allowlist of **last-hop radio addresses**. In the direct condition the outer devices accept each other and the middle device accepts no data. In the relay condition the outer devices accept only the middle device, which accepts both. Both media can still carry or sense every physical transmission. Ignored receivers can experience carrier sensing, interference and collisions. A field chain whose endpoints are outside one another’s carrier-sense range could behave differently.

One source enqueues a 32-byte tagged message with one six-byte final target, 16-byte mesh header, Flood kind, TTL 3 and priority 4. Every request or echo therefore carries 54 bytes of mesh datagram before lower-layer headers. The receiver enqueues one same-sized echo on application delivery. The sender timestamps admission attempts and matching echoes on its local clock, including waiting for the next poll. The receiver records first application delivery independently. A received message retains the TTL after traversal, so subtracting that TTL from 3 verifies the path in each direction without adding a hop counter. All observed paths must match their treatment for the controller to accept a run.

The controller changes the mask, waits three seconds and starts six seconds of periodic requests. It tests 2 requests/s and 25 requests/s, corresponding to 12 and 150 offers per trial. Scheduled requests enter at the first applicable 20 ms firmware loop pass. Collection continues for approximately three seconds after the offer window. RTT is calculated using the origin clock; an echo counts as timely if observed within two seconds of its own offer. The receiver timestamp is in that receiver’s uptime domain. Subtracting a timestamp at the issuer from one at the receiver would require a calibrated clock mapping. Board-side per-request records stay in memory until the controller asks for the post-window dump. The resident real-time instrumentation cost was not independently timed.

Hardware uses ten repeated temporal blocks, each crossing both rates and topologies in a seeded, shuffled order. Issuer, relay and echoer rotate across the three boards between blocks. These blocks sample one bench over a single session. Simulator seeds 1–10 select independent ns-3 RNG runs and randomly offset the three 20 ms loops, with identical offsets and workloads for treatments within a seed. Simulated boot uses an exact 20 ms schedule. Real firmware sleeps for the FreeRTOS interval after each pass. Pilots use block 11 and are kept separately. A first hardware setup attempt stopped before any offers when the firmware’s info response followed a partial boot-log line. Its transcript is retained in raw/pilot-c3. The console parser was corrected before the successful physical pilot.

The run-level estimates are the request delivery proportion, two-second echo completion proportion, median RTT and 90th percentile RTT among all received echoes. The summary gives each of ten blocks equal weight. It reports percentile bootstrap intervals for the mean of each block-level measure, resampling whole blocks 20,000 times. A paired difference uses the same block for both conditions. A degenerate interval at 100% reports no observed block variation. Ten blocks on one physical installation cannot estimate a population-wide failure bound or hardware-to-hardware variability beyond these boards.

## Reproduction

Run from the root of the Tet checkout. Record software revisions from [trial.json](trial.json). Check out Bricks at the SHA in bricks.commit. The simulator needs ns-3.44 installed with Wi-Fi and the dependencies required by Bricks' Schwi CMake target. The hardware build needs ESP-IDF 6.1, the RISC-V toolchain, pyserial and esptool. The plotting environment needs Python 3, NumPy and Matplotlib.

```sh
H=experiments/network/hardware
R=/tmp/tet-hardware-fresh        # choose a new directory
mkdir -p "$R"
test "$(git -C "$BRICKS_DIR" rev-parse HEAD)" = "$(cat bricks.commit)"
cmake -S "$H/sim" -B "$R/sim-build" -GNinja -DCMAKE_BUILD_TYPE=Release \
  -DBRICKS_DIR="$BRICKS_DIR" -DCMAKE_PREFIX_PATH="$NS3_PREFIX"
cmake --build "$R/sim-build" -j2
python3 "$H/run.py" --sim "$R/sim-build/mesh_comparison" --first 11 --last 11 --out "$R/pilot-sim"
python3 "$H/run.py" --sim "$R/sim-build/mesh_comparison" --out "$R/sim"

source "$IDF_PATH/export.sh"
IDF_COMPONENT_MANAGER=0 idf.py -C "$H/firmware" -B "$R/firmware" \
  -DBRICKS_DIR="$BRICKS_DIR" -DIDF_TARGET=esp32c3 build
benchd lease soc=esp32c3 --slot relay:soc=esp32c3 --slot echoer:soc=esp32c3 \
  --ttl 15m --reason "Tet three-board direct and relay comparison" -- \
  bash "$H/bench-run.sh" "$R/firmware/tet_mesh_probe.bin" "$R/hardware"

# Use the plotting Python environment for this command.
python3 "$H/analyse.py" --datasets "$R/sim" "$R/hardware/c3" --out "$R/results"
```

The boards require an unencrypted single factory app at 0x10000 and USB Serial/JTAG. The installation utility checks the partition map, saves the affected application sectors in a private temporary directory and replaces only those sectors. The lease wrapper restores them on exit. The probe leaves the game-data partitions in place. Reserve enough time for restoration and renew the lease if recovery takes longer.

The captured runs are in raw/sim and raw/c3. Each directory has a status file giving execution order and outcome, the console or program transcript, and run.csv with one row per intended request. Missing receive fields remain empty. Admission encodes Disnet SendResult numerically (0 queued, 1 busy, 2 too large). Times are milliseconds. The status manifest lists board roles and verifies full output for both endpoints. The analysis rejects incomplete series and never substitutes successful observations for missing ones. The pilot and setup failure are excluded from the fixed ten-block design.

For the saved results, run `python3 experiments/network/hardware/analyse.py --datasets experiments/network/hardware/raw/sim experiments/network/hardware/raw/c3 --out experiments/network/hardware/results`. Block estimates, bootstrap means and confidence limits, paired contrasts and both vector formats of the figure are generated together.

## Investigating the higher-rate relay

The matched simulation can emit per-device counters after its final event. The command below reruns every simulated trial, reads its actual mesh transmission, overflow, expiry, duplication, queue maximum and egress-discard counters, and requires every endpoint observation to match the original run byte for byte after CSV conversion. This checks observer invariance for post-window reads. The physical receiver queue and internal egress counts were outside the board-side probe’s observations.

```sh
python3 "$H/diagnose.py" "$R/sim-build/mesh_comparison" "$R/sim/run.csv" "$R/sim/mesh-counters.csv"
```

The protocol and forwarding sources live under `$BRICKS_DIR/disnet/include/bricks/disnet`. The specific mechanisms used here are `mesh::Mesh::schedule` (maximum forwarded packets waiting on each link) and `mesh::Mesh::transmit` (radio byte credit). The wire dimensions come from `mesh_protocol.hpp`. The ESP-NOW board setup follows Tet's `devices/semaphore/main/main.cpp`. Both sides import `include/bricks/tet/radio/firmware_mesh.hpp`.
