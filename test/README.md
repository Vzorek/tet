# Tet LVar tests

Run the host tests from the repository root:

```sh
cmake -S tet/test -B /tmp/tet-lvar-build -DCMAKE_BUILD_TYPE=Debug
cmake --build /tmp/tet-lvar-build -j2
ctest --test-dir /tmp/tet-lvar-build --output-on-failure
```

`bayou_journal_tests` and `chronicler_preserving_tests` exercise the bounded
Bayou storage path using the real Chronicler and simulated NOR flash, including
checkpoint reserve, wraparound, recovery, write cuts and erase failures; also in the
device journal, with control and clock records between the frames.
`device_journal_tests` covers the device journal itself.
`bayou_journal_schwi_tests` adds Schwi radio partitions/reconnection, out-of-order
and duplicate retries, application restart, and refusal without an acknowledgment
when storage fills. Its fixed contribution table is a small test model, not the
TypeScript Bayou engine. These three targets also build with
`-DTET_BUILD_RUNTIME_TESTS=OFF`; they do not require mQuickJS.

`shared_tests` covers the values and order of the [shared state](../docs/shared-state.md) proposal
without radio or a game; `shared_play_tests` the writes one device of the `raid-boss` example makes
and journals, and `full_final_schwi_tests` the same through `Node`.

`bayou_replica_tests`, `bayou_transport_tests` and `bayou_native_journal_tests`
exercise the C++ replica, binary transport and durable journal directly.
`bayou_setup_tests` checks setup resolution and the fixed random-draw vectors that a
history's replay depends on. `bayou_js_tests`' `widths::run` runs the `widths` example,
every width and device id guards, on runtime JS and checks its state bytes after each
event and its payloads through a journal.

Games run on runtime JS only; what the deleted reference backend's suites covered is
listed in the [commitment engine](../docs/commitment-engine.md)'s stage 5a.

`full_final_schwi_tests` runs `ts/games/lights-score` through `Node` over Schwi in the
default mode: a bust made on a stale `observe.global` read stays whole on the device and at
the root, which never judges an event and publishes the player's score; a player's power cut
before its records went out loses none, and a restarted root rebuilds its views from its
archive. With `lights-score-paused`, a bust made in a pause the player did not hear is kept, and the
organizer's [pause corrections](../docs/neighborhood-interactions.md#pause-corrections) are
delivered while paused, sent until delivered and across a root restart, undelivered at a
resume, an environment value lowered at a new generation reaches every table by gossip and
stays low, and a value's 128th correction is refused. With `full-invariants`, the root's
[game invariants](../docs/neighborhood-interactions.md#game-invariants) are raised and
cleared as play goes on, found again after a restart, and warned of before a correction;
200 players of 8 fields are checked in the MCU's arena, timed. See
[local effects are final](../docs/neighborhood-interactions.md#local-effects-are-final).

`full_neighbor_schwi_tests` runs `ts/games/full-charging` through `Node` over Schwi: the
charging and partial-packs walks under a full root. Packs dock and undock by signal
strength, draw from the nearest open charger heard lately, survey the best level in
reach, drain, recharge and fire by ticks, read the trigger and battery through the poll
function, and shield against a storm by the battery; the root's view of every
device is its state as played, and no device publishes. Its merging cases compare the
pack's ticks merged and unmerged: equal after every step of 20 random seeds, replayed
equal by the root, and measured for records and flash written; a pack out of the root's
reach for ten minutes sends every record once back. `always_ticks` plays `full-ticks`
under `"always"` on Bayou histories. `console_views` reads the root's views through the
[live-view console queries](../docs/console-library.md#live-views): every device and its
values, field descriptions, and the packs' `onEnter` and `onLeave` at a charger with the
charger's full id. See
[both kinds of root](../docs/neighborhood-interactions.md#both-kinds-of-root) and [tick
merging under a full root](../docs/neighborhood-interactions.md#under-a-full-root).

`ghostbuster_schwi_tests` plays the [GhostBuster example](../docs/ghostbuster-game.md),
through `Node` over Schwi in the default mode: a charger refills a pack
at touch, a beam leaves a ghost untouched, an angry ghost drains a pack from 9 m and an
artefact beside it, a beam charges the artefact once its buttons raise its rate and
drains the portal, tenfold while a charger's button is held, until the portal closes; the
root's view of every device is its state as played. `ts/test/ghostbuster.test.ts`
checks the package and its rules.

`bayou_owner_link_tests` and `bayou_evidence_tests` cover bounded routing and input
references. The companion `bayou_compaction_tests`, `bayou_compact_journal_tests` and
`bayou_root_archive_tests` check stable summaries, proof retention, power-cut
recovery and exact historical lookup. See [history compaction](../design/history-compaction.md).

`bayou_window_tests` fills the device session's operation window with worst-case
records (every varint at five bytes) and checks that it compacts into one
4,079-byte checkpoint while one operation more does not. It prints the host RAM
of a device session. See [device limits](../docs/runtime.md#device-limits).

`bayou_host_tests` carries fake NTAG cards of the `card-trucks` example
between two box hosts and an office root, full and partial: state continuity and the
root's card views, removal during every write of a visit, a host dying before its
record, host reboot, refused cards, and guest requests through a host's outbox until
it is full. It prints the host RAM of a guest class, and how often an idle host's renderer
runs ([presentation](../docs/runtime.md#presentation)). See [guests](../docs/guests.md).

`run_control_schwi_tests` runs `Device` over real Chronicler, Flood and Schwi with
receiver-side loss, sending through an `Airtime` budget as `Node` does. It measures
register packets per second in agreeing neighbourhoods and how long commands, rejoins,
restarts and newcomers take, and bounds them against the previous fixed 2 s broadcast.
See [register dissemination](../docs/distribution.md#register-dissemination). It also
checks the organizer's starts and pauses stopping at the timeline's restart reserve, and a
root restart's pauses using it ([paused events](../docs/runtime.md#paused-events)), that run control and the clock save
survive a restart in the device journal, and that a full journal stops input without
throwing ([restart and session switch](../docs/runtime.md#restart-and-session-switch)).

`airtime_tests` checks the resident's [airtime](../docs/runtime.md#airtime) token bucket:
burst, rate, priority, Flood versus nearby, the transfer's share of one token in four,
detaching, and the adapted [Flood TTL](../docs/radio.md#flood-ttl).

`uplink_tests` checks the [uplink](../docs/radio.md#uplink) both game types send events
to the root with: the window, backoff and misses, cumulative acks by run and owner,
streaming, and the `0xc1` frame's bounds.

The board run of a game with a partial root is `tet/devices/semaphore/partial_bench_test.py`.

`finite_set_tests` covers lattice laws, positive thresholds, invalid input,
and runtime universe sizes from 1 to 257 members. The universe size is supplied
at construction, as it will be by the JavaScript definition loader. Storage is
allocated at construction and remains fixed during apply, merge and observe.
Different universe sizes are rejected even if their byte counts are equal.
The future loader must check the memory budget before allocation and check
definition/field identity before merging; count equality is not schema equality.

`lvar_schwi_tests` exercises this integration path:

```text
scheduled button press -> FiniteSet include -> Disnet Flood
  -> Schwi radio -> Disnet Flood -> FiniteSet apply/merge -> threshold render
```

The topology is four devices in a line, five units apart, with a radio range
of six units and a two-millisecond delay per hop. Tests check intermediate
locked outputs as well as eventual convergence:

- All six button orders reach the door through multiple hops using pushes alone.
- Two partitioned groups retain their independent contributions and converge
  through periodic gossip after reconnection. This uses 65 runtime members
  and button indices 0, 8, and 64.
- Dropping every initial packet at the door leaves it locked until gossip repairs
  the missing information after reception resumes.
- Repeated presses in fresh routed packets exercise LVar idempotence beyond
  transport duplicate suppression. Malformed operations are rejected, and a stale
  empty snapshot arriving after completion cannot relock the door.

Assertions remain enabled in Release builds. Failures report source locations.

`scalar_lvar_tests` covers the flag, bounded maximum, and runtime-sized grow-only
counter: idempotence, merge laws, threshold monotonicity, bounds, mismatched
definitions, cumulative writer totals, and overflow without partial mutation.
It also covers sparse writer identities, growth from zero to 65 writers,
different discovery orders, and thresholds whose underlying sum exceeds uint64_t.

`network_levels_lvar_tests` covers the network (connectivity groups, checked against
an independent transitive closure) and levels (maximum per writer): join laws,
threshold monotonicity, delivery order, bounds, and rejection without partial mutation.

`mechanics_schwi_tests` runs the C++ expedition example through the same real
Flood/router/radio path:

- An alarm missed by the output board is recovered from a relaying resident after the origin
  leaves radio range. Repeated raises and attempted clears cannot turn it off.
- Partitioned checkpoint stations contribute different maxima. Healing unlocks
  the gate; late smaller values and invalid values cannot regress or advance it.
- Collectors independently deposit two and three supplies during a partition.
  Gossip establishes five after healing, still below the goal of six. A new
  deposit by a third writer unlocks the depot. Meeting the checkpoint threshold
  additionally enables the combined extraction output.
- All six delivery orders of cumulative totals 2 and 5 from one writer, and 3
  from another, establish exactly 8. Repeated packets, stale totals, and
  over-capacity totals cannot inflate the count.
- A device with no writer entries makes its first contribution while isolated.
  On reconnection, replicas discover the new writer in different orders and
  converge by stable identity. Its next increment reuses its existing entry;
  a delayed retry cannot inflate the count. The fixture transports full 64-bit
  writer identities, including IDs larger than a byte-sized local node index.

The fixture provides button dispatch, push/gossip scheduling, a minimal packet
format, and threshold rendering. It runs the actual LVar implementation and
Disnet Flood through Disnet's existing Schwi transport adapter. It does not run
the JavaScript engine, a production Tet executor, Chronicler, checkpoints, or
hardware drivers. Consequently these are simulator end-to-end scenarios for
the implemented C++ LVar/network path, not full deployed-game tests. Gossip
uses snapshots in the fixture; Bayou session tests cover production history replication.
The expedition fixture gossips cumulative contributions rather than raw adds;
its event dispatch and packet encoding are also test-only.

## Full runtime end-to-end coverage


The former Runner/gossip execution suites and physical fixture were removed with
that execution path. `bayou_node_tests` replaces its Node entry-point coverage:
cached JS, device adapter input, partitions, convergence, compaction and restart. The
remaining Schwi tests exercise C++ replication with fixed test models; they are
not a claim of runtime-JS physical-board validation. `library_tests` retains cache
recovery and object validation with envelope-only fixtures. `bayou_node_tests`
also runs a laptop root that has no device adapter for its device type and replays the
player device's state exactly, and a scoped session whose random environment start value
is the same for the root's own headless part, the loaded classes it replays the players with, and both player devices.
`routing_game_schwi_tests` plays the v3 round of the [routing game example](../docs/routing-game.md)
through `Node` over the Schwi radio in the default mode: sixteen routers, truck guests on
NTAG213 cards, a crash, a refused early `finish` and a win every router shows, the twelve
out of the root's reach too, with the root's view of every router equal to its state.
`routing_game_rg_box_tests` plays a short round with one router on the routing box's
`rg_box` adapter, linked by its identifier: its screen, touch buttons and card workflow
([RG box](../docs/rg-box.md)).

Runtime tests read the `package.bin` that CMake builds with the TypeScript CLI
(`read_package` in `support/runtime_packages.hpp`). The scoped example's setup keys
are the build's stable hashes, `0xf568ac3c` (season) and `0xdd0e9ae0` (team), and
its player has a `generic` device adapter; `partial-counter` declares a minimal one, since a
device needs a device adapter entry for its device type. `support/runtime_packages.hpp` also
holds an independent test encoder for variants (renamed, padded, extra
device adapters, another environment initializer).

`partial_carrier_tests` needs no JS engine: the partial-root frames (`0xc0`–`0xc4`) round-trip,
refuse truncated, trailing and non-canonical bytes, and fit one datagram at their worst;
`LvarTable` gives the same table and digest in every order and on repeats, and grows to
2000 entries with no capacity, each found again and passed on once; `Neighborhood`
orders beacons, expires and evicts; `StateCarrier` converges a 4-resident line at 20 % loss;
20 devices' pending pause corrections go out in at most one frame a second, below the
session traffic.

`partial_neighbor_tests <charging/package.bin>` checks neighbor bindings
([neighborhood interactions](../docs/neighborhood-interactions.md#neighbor-bindings)) on
the charging example's player: `Neighborhood::nearest` with its ties, an aggregate's
oldest heard time and visit stamps; `onEnter` and `onLeave` by range, `where`, leave time,
flapping, pause and restart; the recorded owner id, values and heard times; replay from
the journal with an empty table; `heardWithin` on recorded words. `charging_schwi_tests`
plays the example over Schwi: players walk up to chargers and away, a charger closes and
opens, a pause holds entering back until the run resumes.

`partial_tick_tests <partial-packs/package.bin>` checks ticks and physical state
([neighborhood interactions](../docs/neighborhood-interactions.md#ticks)) on the
partial-packs example's pack: a drain at exactly each period over 30 s asked every 337 ms, a
gap that fires once at its latest period, a boot that makes up nothing, a false guard not
journaled; the poll function polled only after the hardware's `update()`, once for two
ticks of a period, values clamped to their ranges and recorded, a reaction's battery after
its timeline event's data, replay with no hardware at all; a recharge tick bound to the nearest
near charger. These run with
merging off, one `E` per firing. With it on ([tick
merging](../docs/neighborhood-interactions.md#tick-merging)): a released pack's drain and
idle merged in RAM and closed as one `C` record at the 10 s bound, before a check's `E` and
a timeline event's `L` (a run of one period is its `E` records instead), and at a pause; a period with a fire (an LVar contribution) or the
idle that turns the advertised beam off journaled as events; a drain whose guard stops
holding closing its run; a power cut that loses the firings since the last `C` and hands
their sequences out again; and 12 seeds of 400 random steps (presses, a charger coming
and going, checks, timeline events, pauses) whose states and sequences equal those
of the same play unmerged at every step, and whose journals replay the same state.
`partial_packs_schwi_tests` plays the example over Schwi: packs drain, recharge at a
charger, fire while a test holds the trigger, read a clamped battery, stop ticking for a
10 s pause without making it up, and shield themselves from a storm warning when their
battery holds. With a ghost, packs walk up to the charger and buy, one walks off before
its offer is heard and loses its points at the give-up time, and a beaming pack traps the
ghost's ectoplasm; the root journals each side's report. It then measures a pack's journal
over five minutes of play with its ticks merging and not.

`partial_transaction_tests <partial-packs/package.bin> <barter/package.bin> [seeds]` checks
transactions between neighbors ([the transaction
protocol](../docs/neighborhood-interactions.md#the-transaction-protocol)) on the example's
`sale` (loss) and `trap` (doubling), with packs, chargers and ghosts on a simulated line
whose frames a test can drop: the normal sale; a lost offer, accept and confirm in both
modes; a refusal; a request a broken-off visit staged, which the next ending does not send; a restart after each record, a responder's restart between its accept
and its ending (its held mark brings the part back to end given up by its mode, the
initiator's units credited, one ending journaled; in both modes) and its ending torn at
each of its first four flash writes; two packs at one charger and one pack's sales in order; a pause; a new run;
the responder table's duplicates, stale answers, silence when full and expiry; the escrow
ring giving up its oldest, and the table rebuilt at boot; and snapshots written
mid-transaction, which replay with no escrow and are followed by the open parts' held marks. On the barter test game
([`ts/games/barter`](../ts/games/barter/game.ts): `swap`, doubling, and `sell`, loss,
each with legs both ways) it checks
[reservations](../docs/neighborhood-interactions.md#reservations) against the holders' own
rules: a doubling give-up after the holder's rule filled the field loses nothing;
`subtract` cannot spend reserved units, and a merged tick whose `subtractClamped` or
`addClamped` would clamp into a reservation is refused, equal in replay; a lost confirm in
both modes. One randomized harness (20 seeds by default each) runs both games with
walking, loss, cut links and restarts, the barter holders' rules adding to and taking from
reserved fields. Every case counts the units on both sides, reserved units
once: loss never doubles but for what an initiator's reboot allows, doubling never loses,
across reboots too.

`partial_local_tests` covers a device's own play on a device journal (one partition, a
`DeviceJournal` with a started run): `Outbox` backoff (1, 2, 4, 8, 8 s), cumulative acks
and restart resend; the `E`, `L`, `R` and `P` records round-trip at their worst and a
record torn at every write position is dropped whole; `LocalPlay` on the golden package
(recorded reads, LVar thresholds, requests, timeline events in order, a reaction's schedule),
a restart that replays to the same state and resends exactly its unsynced requests, an
ack that marks them synced so the next restart resends none, the 8-unacked bound across
a restart, a snapshot that shortens replay to the same state, a power cut at every write
of a claim (the request is journaled again at boot when the cut fell after its event),
and a full journal that refuses input and timeline events and reports it, also after a restart.

`partial_root_tests` covers the root's side on the golden package's referee: `Q`, `E` and
`P` records round-trip and a record over its bound does not encode; `RootPlay` applying
requests in order (two claims, one win), duplicates acked again, gaps dropped, out-of-range
data consumed, organizer input through the referee's device adapter, the same root after a restart
without a snapshot and after one (event count, owners' sequences, LVar floors, duplicates
from both sides of it, every timeline event found by number, the index before the snapshot
built on demand), and a full journal that acks nothing and reports it; recovery when the
256th record (a request or a root event) triggers the snapshot, no timeline events pushed again on
replay, 257 owners with the highest ids kept with no device limit and restored from the
snapshot, a snapshot that outgrows one journal record (at 1,536 owners) stopping the root
with nothing more acknowledged, and a record that replays with another outcome refused; `AckBatch`'s 205 owners per frame; the
timeline in the register (`register_timeline`: round trip, sizes for 0, 10 and 50 events, a
full timeline exactly one datagram, malformed timelines refused), its spread between two
`Device`s with a lost push and its order with a pause, replayed the same
(`timeline_flood`), and its budget: game events refused before the organizer's and a
restart's reserve, then one more pause and resume (`timeline_budget`).

`partial_js_tests` loads the golden partial-root runtime package (`fixtures/package-partial-golden.hex`,
ABI 2, pinned by `ts/test/partial-package.test.ts`) and runs its classes through `JsGame`'s
partial-root entry points: recorded reads, LVar thresholds and contributions, requests, the
root's rule and timeline events, a reaction's schedule, refusals and failures; see
[partial-root runtime exports](../docs/bayou-runtime.md#partial-root-runtime-exports).

`partial_run_schwi_tests` plays the golden partial-root package through `Node` and `PartialRun` over
Schwi: a referee root and three player devices on `RecordingHardware`. Neighborhood reads and
LVars converge, a claim is acknowledged and pushes a timeline event once, a second does not, paused devices
refuse their buttons while the organizer's still work; a device and the root restart from
their journals; and a device filling an 8-sector journal stops with `Error::StorageFull`,
indicated on every tick, until a new run clears it. Every host test runs `Node` as
`tet::test::Node`, on the recording hardware of
[`support/recording_hardware.hpp`](support/recording_hardware.hpp).
`partial_run_journal_tests` is the same source built on
[`ForwardingJournal`](support/forwarding_journal.hpp), a second `chronicler::Journal` that
offers only the concept's API: the device journal and the partial-root runtime compile and play
on it, so they reach for nothing past the concept.

`package_tests` needs no JS engine. It decodes the golden package shared with the
TypeScript build (`fixtures/package-golden.hex`) and a hand-assembled one,
rejects truncated, trailing, unsorted, duplicate and out-of-range packages and
pause bytes,
counts the reads of decoding an index while skipping 50 KB of code, round-trips
setups and sessions, runs `validate_setup` over a table
with every problem code, checks that an ABI 2 header is ABI 1's with another ABI byte and
that a 301-device setup is valid (no device limit), and checks the environment derivation's
test vector.

`node_clock_schwi_tests` ports the clock-recovery scenarios of the removed run-control
suites to runtime `Node`. A full root with file archives and two player devices run the cached
combat package over Schwi radio and Disnet Flood. It checks that a restarted root
resumes its clock from neighbours and pauses at its boot, refusing local input until
then; that a lonely root skips 7 days and dates the pause 10 s after its last save;
that a disconnected, restarted player device keeps its run and phase and is never ahead;
repeated player-device, root and whole-field restarts without losing committed events; and
that u32 session-clock exhaustion stops the run with the hard error `Error::Clock`,
indicated on the next render tick, without admitting an event. The
renderer's pause argument is checked along the way. `bayou_js_tests` additionally
proves that rendering in either phase cannot alter replay or admission, and that events of
all 23 payload words, each at its five-byte worst case, replay equal on the root, after
the trimmed wire, and after recovery from the journal.

`bayou_relay_tests` and `node_relay_schwi_tests` cover [relays](../docs/relays.md):
the relay ring's byte capacity, eviction order and dedupe, carried routing and the
turns between histories and traffic classes; then, through `Node` over Schwi, an owner
committing through a walking relaying resident, a relaying resident that keeps its own history's share, and
three relaying residents under 20 % loss. Their device-gossip and clock-announcement cases went
with those mechanisms in step 7 of [games with a partial root](../docs/partial-root-games.md#6-deletions).

`bayou_publication_traffic_tests` and `node_publication_schwi_tests` cover
[publications](../docs/publications.md): frames, tables and passing values on between
residents; then, through `Node` over Schwi with the `publications` package, a neighborhood
value in and out of reach, a global value crossing three hops under loss and
reordering, identical environment values on every resident and the root, and publications
sharing the budget with a resident's history and its relay, all under a full root since
step 7 (games with a partial root share state through the state carrier instead).

`node_loading_tests` wires devices directly and checks [session loading](../docs/runtime.md#loading-a-session)
with the runtime `partial` and `combat` packages:

- An unassigned device reports `unassigned` without the game and runs no JS, yet
  still asks for the game. Unknown classes, missing device adapters, unused setup keys
  report their reason and are not evaluated again in the same run.
- Ranged loading: the heap peak while a device loads the partial-root package grows by
  less than 2 KiB when the package gains a 40,000-byte device adapter for another device type.
- Missing session, setup and game are awaited one by one, evaluated only when
  the library changes, and the part loads when the last one arrives.
- A bundle that throws fails the load; unrelated library activity does not run it
  again, and a new run is evaluated afresh.
- The root refuses unknown classes, listing every problem, before
  touching run control, also through `Device::load_session`; duplicate MACs are never stored.
- A crash storing a new run's register (read-only host flash), and power cut at
  each write of a run switch: the previous run stays in force with its events, or
  the new run starts empty. Reloads keep the run, new sessions start paused, and a
  full-root player device's sequence numbers continue across compaction and restarts and
  are all committed.
- Legacy control storage, including older firmware's `tet_control` journal at the
  start of the merged `tet_journal` partition, is refused at boot and cleared only by
  `Node::clear_legacy_run_control`, which keeps the library and refuses current storage.

`node_loading_schwi_tests` runs a root, two player devices and an unassigned resident in a
Schwi line, where the far player device reaches the root only through the unassigned
resident. Package variants of `partial` (other names, padded logic) span many chunks.
It covers blank devices fetching session, setup and game with and without 30%
loss; neighbours serving an erased device without the root; restarts during a
transfer; late assignment by a new setup revision; cache pressure on a small
library, where only the least recently used game is dropped and setups and
sessions stay; a game uploaded to the root while another session is played; and
the download time of a 64 KiB game along the line under the airtime budget.

## RG box native UI

The regular CTest suite includes RG box interaction, screen decoding, native
status, card workflow and audio asset checks. Its real LVGL shell/modal test is
a separate headless build, using the firmware's downloaded LVGL 9.4 source:

```sh
cmake -S tet/test/rg_box_ui -B /tmp/rg-box-ui-build
cmake --build /tmp/rg-box-ui-build -j4
ctest --test-dir /tmp/rg-box-ui-build --output-on-failure
```

It writes main, popup, closed and error PPM previews into the build directory.
See [RG box hardware and interaction](../docs/rg-box.md) for UI ownership,
input rules and validation limits.

Persistent device identifiers are covered by `device_identifier_tests` (real
discovery frames, freshness/duplicates and setup linking), `rg_box_settings_tests`
(NVS persistence and failed commits using a host shim), and the native LVGL
settings dialog. See [device linking](../docs/device-linking.md) for the API.

`shared_state_measurements` and `flag_race_schwi_tests`' `crowd` and `clock` take the
[shared-state measurements](../docs/research/2026-12-09-shared-state-measurements/README.md):
channel load and loss, gossip, reconnects, floods, the session clock and the root's tables,
over Schwi's ns-3 backend. They build with `-DSCHWI_WITH_NS3=ON` and take minutes, so only
`ctest -C Measurements -L measurements` runs them; the doc's `run_all.sh` reruns its numbers.

`live_console_demo` is not a test: it runs `full-charging` in real time over Schwi, packs
walking between two chargers, and serves the root's console on a pseudo-terminal for the
admin's [live view](../../admin/docs/live-view.md#trying-it-without-boards).
