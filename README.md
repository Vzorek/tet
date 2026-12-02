# Tet LVar runtime

Bayou game definitions are TypeScript; state types, actions, replay, stable
effects, commitment, binary transport and persistence are C++.
`npm run build --prefix tet/ts` analyzes the game and emits native rule tables
plus numeric JavaScript registration data. Operation, field, predicate and target
names become codes in the build group. Generated stable-effect descriptors can
be omitted from packets and recovered from their operation codes.

See [native Bayou games](design/bayou-native.md) for the architecture, code format,
memory limits and Schwi/Chronicler integration. Messages use bounded binary
records and u32 metadata, with no JSON, digests, negotiation or fragmentation.
The earlier TypeScript replication implementation remains a host test reference;
it is not included in native games. The existing C++/mQuickJS LVar path below is unchanged.

The beacon, button-and-door, expedition, radio-line, river-crossing, flood-watch and
pump-house games execute through mJaculus with mQuickJS, the C++ LVars, Chronicler, Disnet, and Schwi. Simulation supplies hardware
events, outputs, radio delivery, and NOR flash operations. Game handlers,
merging, logging, recovery, and replication run in the production runtime.

## Build and run

From the repository root:

```sh
npm install --prefix tet/ts
cmake -S tet/test -B /tmp/tet-full-build -DCMAKE_BUILD_TYPE=Debug
cmake --build /tmp/tet-full-build -j3
ctest --test-dir /tmp/tet-full-build --output-on-failure
```

CMake builds the local `mjaculus` component and fetches pinned mQuickJS sources.
Offline builds can set `FETCHCONTENT_SOURCE_DIR_MQUICKJS` to a checkout of the
pinned revision. Select an existing Node dependency installation with
`TET_NODE_MODULES`. See `mjaculus/README.md` for the C++ compatibility surface.
`TET_BUILD_RUNTIME_TESTS=OFF` skips mQuickJS tests while retaining native Bayou,
Chronicler, Schwi and lattice tests. The native game test still uses the host
TypeScript compiler and Z3 to generate its C++ tables.

`ts/build.mjs` turns a game manifest into a game package. A manifest lists each
class with its adapters, one per hardware type it supports. It names no devices; which device plays which class
is a setup (see `design/distribution.md`).

The build type-checks TypeScript and bundles each class with each of its adapters.
It rejects cross-class implementation imports. It then
runs every bundle once under Node with a recording stub of the native module. That
checks the class registers itself completely, and extracts its configured choices
and the shared state definition. For each game it emits:

- `package.bin`: the package, decoded by `include/bricks/tet/package.hpp`.
- `package.hpp`: the same bytes and package id as C++, for host tests and the
  test firmware.
- `package.json` and `bundles/`: a readable descriptor and each bundle's code.

Authoring sources import `tet`. The build resolves these imports to the firmware
interface and lowers bundles to synchronous ES5 scripts for mQuickJS. The shared
`ts/runtime.js` is compiled separately into `bricks/tet/runtime_source.hpp`
(`cmake/runtime_source.cmake`), so each game package excludes the runtime.
Existing ES-module packages need rebuilding. Runtime identity registries use
strong references until engine destruction; mQuickJS does not provide weak
collections or `Object.freeze`, so declaration objects are not frozen on-device.
C++ still validates operations and replication state.

The package id is its truncated SHA-256 and travels in every envelope as the
definition id, next to the loaded schema fingerprint. A device's writer identity
is its MAC. These identifiers detect mismatches and are not authentication.

## Execution

```text
hardware input -> JS adapter -> declarative handler -> concrete modifications
  -> Chronicler commit -> RAM apply -> push -> Disnet/radio -> peer commit
  -> local threshold evaluation -> JS hardware renderer
```

The production modules are `engine.hpp`, `envelope.hpp`, `runner.hpp`,
`journal.hpp`, `package.hpp`, `objects.hpp`, `library.hpp`, `replicator.hpp`,
`run_control.hpp`, `game_clock.hpp`, `gossip.hpp`, `relay.hpp`, `device.hpp` and `node.hpp`. `ts/runtime.js` implements the authoring interface in mJaculus.

`Node` is everything a board runs: the object library, its replication between
neighbours, and a `Device` playing the part the current setup gives to the board's MAC.
Give it four partitions (register, journal, two for the library).

`Device` follows run control: it stores the root's register, loads the session's
bundle paused, starts, pauses and switches runs, and keeps the game clock. Connect
`device.send`, `device.send_nearby` (one hop), `device.receive`, `device.input` and
`device.poll`. The manifest's optional `game.pausedEvents` (`discard` or `keep`)
decides about events made during a pause the device had not heard of; see
`design/distribution.md`.

To use a Runner without run control, construct Journal over a dedicated Chronicler instance, then Runner using the
generated definition and game-run identity. Connect `runner.send` to routed
Disnet send, delivered payloads to `runner.receive`, and hardware event names to
`runner.input`. Give a `Gossip` the runner's `_seen` and `find`, and poll it;
apply `runner.render()`'s JSON result to hardware. Calls must be serialized.
Runner/Journal exclusively own writes to their log.

A handler prepares its complete batch before persistence. One Chronicler record
commits that batch before RAM changes or transmission. Counter adds become
cumulative writer totals, or amounts in games that discard paused events. Receiving or replaying records never executes handlers.
Duplicate identities do not append again; conflicting reuse is rejected. A log
append failure faults the runner until recovery.

Explicit checkpoints contain materialized state, seen modification identities,
and the last local sequence. Recovery restores the latest committed checkpoint
and applies its later records. It scans the log to locate the checkpoint but
does not apply the covered prefix. Chronicler excludes a torn final record.
New events are pushed once; `gossip.hpp` finds and sends what neighbours lack, and never
sends checkpoints. Replay and gossip read one bounded record at a time.

## Current limits

- Full history is retained. Journal refuses an append that would wrap over it.
- Checkpoints must fit one Chronicler record/sector. Larger games need a
  multi-record checkpoint protocol.
- State and seen IDs live in RAM; seen IDs grow with history. Preparing a batch
  temporarily copies state. Long games need explicit memory budgeting.
- JavaScript arena is fixed at 16K words (64 KiB on ESP32, 128 KiB on 64-bit
  hosts), with a 100 ms handler watchdog and a 2 s script-loading watchdog.
  Native state uses separate memory. Initial limits: 256 fields, 65,535 set members,
  256 network nodes,
  ten operations per handler batch, and the selected router's packet size.
- Fields (flag, set, maximum, counter, network, levels and records of them),
  immediate operations, `together`, and threshold rendering are supported.
  `derive` and `after` explicitly reject registration pending durable continuations.
- Hardware inputs are payload-free. Duplicate physical events/item scans need
  additional identity handling; packet retries are already idempotent.
- Tests restart application/Jaculus/Chronicler over retained flash while keeping
  the routing session. Full radio reboot identity handling and physical ESP
  hardware have not been tested here.

The ESP-IDF component links the same runtime sources. Host flash shims are confined
to `tet/test/host_flash` and are not used by firmware. See `tet/test/README.md` for
coverage details.
