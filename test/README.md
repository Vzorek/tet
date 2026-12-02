# Tet LVar tests

Run the host tests from the repository root:

```sh
cmake -S tet/test -B /tmp/tet-lvar-build -DCMAKE_BUILD_TYPE=Debug
cmake --build /tmp/tet-lvar-build -j2
ctest --test-dir /tmp/tet-lvar-build --output-on-failure
```

`bayou_journal_tests` and `chronicler_preserving_tests` exercise the bounded
Bayou storage path using the real Chronicler and simulated NOR flash, including
checkpoint reserve, wraparound, recovery, write cuts and erase failures.
`bayou_journal_schwi_tests` adds Schwi radio partitions/reconnection, out-of-order
and duplicate retries, application restart, and refusal without an acknowledgment
when storage fills. Its fixed contribution table is a small test model, not the
TypeScript Bayou engine. These three targets also build with
`-DTET_BUILD_RUNTIME_TESTS=OFF`; they do not require mQuickJS.

`bayou_replica_tests`, `bayou_game_tests`, `bayou_transport_tests` and
`bayou_native_journal_tests` exercise the C++ state, action interpreter, binary
transport and durable replica directly. `bayou_native_schwi_tests` builds the
TypeScript declaration in `ts/native` into native C++ tables and runs the actual
replica, scheduler and Chronicler journal under Schwi. It checks timeout/late
reconciliation, compiled numeric effect references, and checkpoint restart
under two radio delivery schedules. No JavaScript game runtime is loaded.

`bayou_combat_schwi_tests` runs the [Last shot combat game](../ts/native/partitioned-combat/README.md)
on four simulated devices. A kills B while partitioned from an already-committed
environmental death of A. Reconciliation keeps B dead, catches A's local health
display up over one second, and forbids further attacks once A learns the truth.
Seven scenarios cover both attack directions, late and invalidated-precondition
reconciliation, loss, duplicates, commitment and offline journal recovery.
The game is rebuilt from its public TypeScript definition during normal CMake
builds, and this regression runs in CTest, including with runtime tests disabled.

`bayou_owner_schwi_tests` is the [per-device combat regression](../ts/native/owner-combat/README.md).
Unlike the older shared-history fixture, each player stores only its own state
and root replays separate owner journals. Five schedules test partitioned hits,
cross-owner receipt gaps, loss, reordering, duplicates, background load and a
sender reboot before the hit arrives. `bayou_owner_link_tests`, `bayou_evidence_tests`
and `bayou_publication_tests` cover bounded routing, input references and scoped
publication, including shared root airtime and environment component merging.

`bayou_compaction_schwi_tests` runs 480 operations through four hot history slots,
with partitioned execution, repeated compaction and restart. Root keeps the full
file archive and serves old records after hot-cache eviction. The companion
`bayou_compaction_tests`, `bayou_compact_journal_tests` and
`bayou_root_archive_tests` check stable summaries, proof retention, power-cut
recovery and exact historical lookup. See [history compaction](../design/history-compaction.md).

For real ESP32-C3 tests, [firmware_native](firmware_native/README.md) contains
the ESP-IDF fixture and Benchd driver for the generated native game. Its physical
scenario includes full-capacity admission, actual ESP-NOW duplicate delivery,
checkpoint/reboot recovery and measured packet/RAM bounds. The legacy physical
regression remains `tet/firmware/bench_test.py`.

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

- An alarm missed by the output board is recovered from a relay after the origin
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
uses snapshots in the fixture; the full runtime tests below cover production
modification-log replication.
The expedition fixture gossips cumulative contributions rather than raw adds;
its event dispatch and packet encoding are also test-only.

## Full runtime end-to-end coverage

`runtime_schwi_tests` loads bundles from the game packages built from the actual
beacon, button-door, expedition and radio-line TypeScript manifests, with each device's class and
choices assigned in the test. Each device runs its own Jaculus machine and production
Engine/Runner. Actual Chronicler code runs over simulated NOR flash; actual Disnet
Flood runs over Schwi radio. The earlier fixture tests remain lower-level coverage.

The full tests cover button orders, intermediate outputs, partitions, log gossip,
deduplication, checkpoint plus suffix replay, application restart, and torn CRC
commits that must not be published. Wrong run/definition/schema IDs, conflicting
identities, remote checkpoint packets, malformed packets, and invalid operations
are rejected. A full journal must fail without overwriting history.

The expedition scenario executes the actual alarm, checkpoint, collector, and
board classes and adapters. Five deposits stay below threshold despite retries;
the sixth enables extraction when checkpoint progress is known. A collector
continues its cumulative total after checkpoint/restart without replaying add.

`run_control_schwi_tests` runs `Device` with a root and three devices in a line, each
with a skewed local clock: load paused, start, pause, both `pausedEvents` policies,
missed pause windows, restarts, checkpoints, switching and interrupted switches, and
the game clock including root restarts.

`river_crossing_schwi_tests` plays a game using both, under both `pausedEvents`
policies: any route and different patrols, a partition with an unheard pause, restarts,
checkpoint recovery, all 120 delivery orders of five events with duplicates, and
malformed modifications rejected as whole batches.

`library_tests` covers hashing, setups and sessions, the game cache, and a power cut at
every flash write of a compaction. `node_schwi_tests` runs six blank boards in a line that
fetch a game from the root, with lost and damaged packets, restarts, invalid parts and new
revisions.

`gossip_schwi_tests` covers the exchange between neighbours, its traffic, circular buffers,
and a walking transceiver that links two stations.

`time_schwi_tests` covers thresholds over game time with `pump-house`: exact moments, the
same result for every order of arrival with restarts and checkpoints, that nothing is taken
back, and boards that catch up after being out of reach or off.

`field_schwi_tests` plays whole games of `flood-watch`: 18 stations at ten places that
cannot hear each other, and eight walking players whose badges are the only link. Players
choose where to go by what their badge shows. It covers distribution, play to the end with
pauses, restarts, packet loss and drifting clocks under both `pausedEvents` policies, a root
restart and a change of session. An independent model computes from the events what every
board must show and hold. Run it with a number to play that many seeds.

The commands above now build the full tests by default and require the Node and
Jaculus dependencies described in `tet/README.md`.

## Deterministic capture regressions

`bayou_random_tests` and `bayou_capture_game_tests` exercise the
[scavenger device class](../ts/native/scavenger/README.md), built from the public
codec/action API. They check deterministic scalar and full-list capture reads,
action operands, local admission, late and failed-precondition reconciliation,
duplicate/reordered delivery, binary packet size and journal recovery. Both run
in the normal CTest suite, including with `TET_BUILD_RUNTIME_TESTS=OFF`.

## Large review and benchmark workloads

The [2026-12-02 review](reports/large-review-2026-12-02/README.md) records the
correctness findings, open authoring gaps, resource limits and reproduction
commands. It includes three [larger TS games](../ts/native/stress-games/README.md).
`bayou_large_review_tests`, `bayou_large_storage_tests`, benchmark smoke profiles
and the four-node `bayou_stress_schwi_tests` run in normal CTest.

For extended runs, invoke `bayou_stress_schwi_tests --large`,
`python3 tet/test/run_large_benchmark.py` from the repository root, and the
[storage fault matrix](storage_faults/README.md). Host object sizes exclude
platform costs; concurrent root memory and sequential owner sweeps are different
measurements. Hardware reproduction requires a Benchd claim.
