# Tet LVar tests

Run the host tests from the repository root:

```sh
cmake -S tet/test -B /tmp/tet-lvar-build -DCMAKE_BUILD_TYPE=Debug
cmake --build /tmp/tet-lvar-build -j2
ctest --test-dir /tmp/tet-lvar-build --output-on-failure
```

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
