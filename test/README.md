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

`run_control_schwi_tests` runs `Device` over real Chronicler, Flood and Schwi with
receiver-side loss. It measures register packets per second in agreeing
neighbourhoods and how long commands, rejoins, restarts and newcomers take, and
bounds them against the previous fixed 2 s broadcast. See
[register dissemination](../docs/distribution.md#register-dissemination).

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
uses snapshots in the fixture; Bayou session tests cover production history replication.
The expedition fixture gossips cumulative contributions rather than raw adds;
its event dispatch and packet encoding are also test-only.

## Full runtime end-to-end coverage


The former Runner/gossip execution suites and physical fixture were removed with
that execution path. `bayou_node_tests` replaces its Node entry-point coverage:
cached JS, adapter input, partitions, convergence, compaction and restart. The
remaining Schwi tests exercise native replication and reference games; they are
not a claim of runtime-JS physical-board validation. `library_tests` retains cache
recovery and object validation with envelope-only fixtures.

`node_clock_schwi_tests` ports the clock-recovery scenarios of the removed run-control
suites to runtime `Node`. A full root with file archives and two players run the cached
combat package over Schwi radio and Disnet Flood. It checks that a restarted root
resumes its clock from neighbours and pauses at its boot, refusing local input until
then; that a lonely root skips 7 days and dates the pause 10 s after its last save;
that a disconnected, restarted player keeps its run and phase and is never ahead;
repeated player, root and whole-field restarts without losing committed events; and
that u32 session-clock exhaustion fails explicitly without admitting an event. The
renderer's pause argument is checked along the way. `bayou_js_tests` additionally
proves that rendering in either phase cannot alter replay or admission.

`node_loading_tests` wires boards directly and checks [session loading](../docs/runtime.md#loading-a-session)
with the runtime `mini` and `combat` packages:

- An unassigned board reports `unassigned` without the game and runs no JS, yet
  still asks for the game. Unknown classes, missing adapters and legacy string
  choices report their reason and are not evaluated again in the same run.
- Missing session, setup and game are awaited one by one, evaluated only when
  the library changes, and the part loads when the last one arrives.
- A bundle that throws fails the load; unrelated library activity does not run it
  again, and a new run is evaluated afresh.
- The root refuses unknown classes and legacy choices before touching run
  control, also through `Device::load_session`; duplicate MACs are never stored.
- Power cuts, simulated with read-only host flash, while storing a new register,
  erasing the journal, or storing the journal binding. Reloads keep the run, new
  sessions start paused, and a full-root player's sequence numbers continue across
  compaction and restarts and are all committed.
- Legacy control storage is refused at boot and cleared only by
  `Node::clear_legacy_run_control`, which keeps the library and refuses current storage.

`node_loading_schwi_tests` runs a root, two players and an unassigned board in a
Schwi line, where the far player reaches the root only through the unassigned
board. Package variants of `mini` (other names, padded bundles) span many chunks.
It covers blank boards fetching session, setup and game with and without 30%
loss; neighbours serving an erased board without the root; restarts during a
transfer; late assignment by a new setup revision; cache pressure on a small
library, where only the least recently used game is dropped and setups and
sessions stay; and a game uploaded to the root while another session is played.
