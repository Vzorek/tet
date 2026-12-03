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

`bayou_window_tests` fills the device session's operation window with worst-case
records (every varint at five bytes) and checks that it compacts into one
4,079-byte checkpoint while one operation more does not. It prints the host RAM
of a device session. See [device limits](../docs/runtime.md#device-limits).

`bayou_proxy_tests` carries fake NTAG215 cards of the `card-trucks` example
between two box readers and a full root: state continuity, re-reports and the
root's card view, removal during every write of a tap, a reader dying before its
report, a full ring, reader reboot and refused cards. It prints the reader RAM of
a hosted class. See [proxied devices](../docs/proxied-devices.md).

`run_control_schwi_tests` runs `Device` over real Chronicler, Flood and Schwi with
receiver-side loss, sending through an `Airtime` budget as `Node` does. It measures
register packets per second in agreeing neighbourhoods and how long commands, rejoins,
restarts and newcomers take, and bounds them against the previous fixed 2 s broadcast.
See [register dissemination](../docs/distribution.md#register-dissemination). It also
checks the 32-boundary timeline cap and the register's size at it
([paused events](../docs/runtime.md#paused-events)).

`airtime_tests` checks the board's [airtime](../docs/runtime.md#airtime) token bucket:
burst, rate, priority, Flood versus nearby, the transfer's share of one token in four,
and detaching.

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
recovery and object validation with envelope-only fixtures. `bayou_node_tests`
also runs a laptop root that has no adapter for its hardware and replays the
player's state exactly, and a scoped session whose random environment start value
is the same for the root's own headless part, its resident replay and both players.
`routing_game_tests` plays a short round of the [routing game example](../docs/routing-game.md)
through `Node`: four routers, trucks as adapter card text, a crash and a win,
with the root's replay of every router equal to the router's own state.

Runtime tests read the v4 `package.bin` that CMake builds with the TypeScript CLI
(`read_package` in `support/runtime_packages.hpp`). The scoped example's setup keys
are the build's stable hashes, `0xf568ac3c` (season) and `0xdd0e9ae0` (team), and
its player has a `generic` adapter; `mini-counter` declares a minimal one, since a
board needs an adapter entry for its hardware. `support/runtime_packages.hpp` also
holds an independent v4 test encoder for variants (renamed, padded, extra
adapters, another environment initializer) and a v3 encoder, used only to check
that superseded packages are refused.

`mini_carrier_tests` needs no JS engine: the mini frames (`0xc0`–`0xc4`) round-trip,
refuse truncated, trailing and non-canonical bytes, and fit one datagram at their worst;
`LvarTable` gives the same table and digest in every order and on repeats; `Neighborhood`
orders beacons, expires and evicts; `StateCarrier` converges a 4-board line at 20 % loss.

`mini_local_tests` covers a board's own play: `Outbox` backoff (1, 2, 4, 8, 8 s),
cumulative acks and restart resend; `LocalLog`'s worst-case checkpoint, checkpoint plus
suffix, and a record torn at every write position; `LocalPlay` on the golden package
(recorded reads, LVar thresholds, requests, notices in order, a reaction's schedule,
replay after a restart, and the 8-unacked bound across a restart).

`mini_root_tests` covers the root's side on the golden package's referee: `RootLog`
records, checkpoints and the notice index rebuilt on recovery; `RootPlay` applying
requests in order (two claims, one win), duplicates acked again, gaps dropped, out-of-range
data consumed, operator input through the referee's adapter, the same root after a restart
and after a checkpoint, LVar reads floored by what records read, and a full journal that
acks nothing; recovery when the 32nd record (a request or a root event) triggers the
checkpoint, no notices pushed again on replay, a checkpoint over its bound marking the
log full instead of throwing, and a record that replays with another outcome refused; `AckBatch`'s 25 owners per frame; `NoticeFeed`'s push, in-order apply, gap
fetch, answer suppression, 1–8 s fetch backoff and 1 KiB ring; the register head's
encoding, including a packet without it.

`mini_js_tests` loads the golden mini-runtime package (`fixtures/package-v4-mini-golden.hex`,
ABI 2, pinned by `ts/test/mini-package.test.ts`) and runs its classes through `JsGame`'s
mini entry points: recorded reads, LVar thresholds and contributions, requests, the
root's rule and notifications, a reaction's schedule, refusals and failures; see
[mini runtime exports](../docs/bayou-runtime.md#mini-runtime-exports).

`package_tests` needs no JS engine. It decodes the golden package shared with the
TypeScript build (`fixtures/package-v4-golden.hex`) and a hand-assembled one,
rejects truncated, trailing, unsorted, duplicate and out-of-range packages and
pause bytes,
counts the reads of decoding an index while skipping 50 KB of code, round-trips
v3 setups and sessions and decodes a v2 setup, runs `validate_setup` over a table
with every problem code, and checks the environment derivation's test vector.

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

`bayou_relay_tests` and `node_relay_schwi_tests` cover [relays and device gossip](../docs/relays.md):
the relay ring's byte capacity, eviction order and dedupe, carried routing and the
turns between histories and traffic classes; then, through `Node` over Schwi, an owner
committing through a walking relay, a relay that keeps its own history's share,
three relays under 20 % loss, mini-root gossip reaching a board two hops away, and the
root's clock announcements of a pausable mini-root game passed on along a line, with
their frames counted ([paused events](../docs/runtime.md#paused-events)).

`bayou_publication_traffic_tests` and `node_publication_schwi_tests` cover
[publications](../docs/publications.md): frames, tables and passing values on between
boards; then, through `Node` over Schwi with the `publications` package, a neighborhood
value in and out of reach, a global value crossing three hops under loss and
reordering, identical environment values under mini and full roots, and publications
sharing the budget with a board's history and its relay.

`node_loading_tests` wires boards directly and checks [session loading](../docs/runtime.md#loading-a-session)
with the runtime `mini` and `combat` packages:

- An unassigned board reports `unassigned` without the game and runs no JS, yet
  still asks for the game. Unknown classes, missing adapters, unused setup keys
  and v2 setups report their reason and are not evaluated again in the same run.
- A v3 package is refused with `rebuild this game` by a board and by the root.
- Ranged loading: the heap peak while a board loads the mini package grows by
  less than 2 KiB when the package gains a 40,000-byte adapter for other hardware.
- Missing session, setup and game are awaited one by one, evaluated only when
  the library changes, and the part loads when the last one arrives.
- A bundle that throws fails the load; unrelated library activity does not run it
  again, and a new run is evaluated afresh.
- The root refuses unknown classes and v2 setups, listing every problem, before
  touching run control, also through `Device::load_session`; duplicate MACs are never stored.
- Power cuts, simulated with read-only host flash, while storing a new register,
  erasing the journal, or storing the journal binding. Reloads keep the run, new
  sessions start paused, and a full-root player's sequence numbers continue across
  compaction and restarts and are all committed.
- Legacy control storage is refused at boot and cleared only by
  `Node::clear_legacy_run_control`, which keeps the library and refuses current storage.

`node_loading_schwi_tests` runs a root, two players and an unassigned board in a
Schwi line, where the far player reaches the root only through the unassigned
board. Package variants of `mini` (other names, padded logic) span many chunks.
It covers blank boards fetching session, setup and game with and without 30%
loss; neighbours serving an erased board without the root; restarts during a
transfer; late assignment by a new setup revision; cache pressure on a small
library, where only the least recently used game is dropped and setups and
sessions stay; a game uploaded to the root while another session is played; and
the download time of a 64 KiB game along the line under the airtime budget.
