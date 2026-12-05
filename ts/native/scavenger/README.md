# Scavenger: named event captures

[game.ts](game.ts) uses the device-class API, scoped state codecs, action
composition and named random captures. It is compiled into C++ tables by the
normal build. TypeScript supplies descriptions; the deployed game has no JS
callbacks, JS datatypes or JS RNG.

```ts
const player = new DeviceClass("player", {
  info: object({ maxHealth: local.number(100) }),
  state: object({
    health: local.number({ min: 0, max: 100 }, 100),
    gold: local.number(0),
    discoveries: global.GCounter(),
  }),
});

const rolls = random.capture({
  damage: random.u32(5, 20),
  loot: random.list(3, random.u32(1, 10)),
});
const explore = sequence(
  player.state.health.subtractClamped(rolls.damage),
  player.state.gold.add(rolls.loot.at(0)),
  player.state.gold.add(rolls.loot.at(1)),
  player.state.gold.add(rolls.loot.at(2)),
);
player.registerEvent("explore", rolls, player.state.health.atLeast(1), explore, explore);
player.registerEvent("discover", player.state.discoveries.add(1));
```

An accepted exploration keeps its original damage and loot if its alive
precondition is invalidated during replay. New explorations are refused when
the player device's current state is dead. Refusal consumes neither an operation
sequence nor journal space. There is one accepted event identity for the whole
composite; its normal and reconciliation actions read the same captured values.

## State and action contracts

`DeviceClass` binds field handles from the class's immutable `info` and mutable
`state` schemas. `local.number` holds a u32 and defaults to zero. Pass inclusive
bounds before the initializer for a bounded field. Numeric actions can read an
info field, as the example's storm action does with `maxHealth`.

The local, neighborhood and global codecs describe visibility for per-device
fields. Each player device owns a separate `discoveries` counter with global
visibility. A singleton class can declare monotonic fields of the environmental state using
`environment.Flag` and `environment.GCounter`. The two-argument event registration
accepts one flag raise or positive literal counter addition.

The example uses `export default player` for its single class. A package can
also default-export an array of classes. The test injects the storm input into
the player device's event history.

`sequence` flattens nested static sequences/arrays in order. Numeric actions are
atomic as a group: checked overflow or an out-of-bounds final state rejects the
whole update. `subtractClamped` clamps at the field's codec minimum. Bounds are
checked in C++, including during replay and reconciliation. The original
`defineGame` declaration remains supported and preserves its existing admission
behavior; new guarded registrations opt into rejecting invalid original input.

## Capture contract

`random.capture` accepts a static key/value object. Each value is either
`random.u32(min, max)` or `random.list(length, random.u32(min, max))`. Bounds are
inclusive. List elements are draws with replacement, so repeats are allowed.
Lists have 1–64 elements, with at most 32 names and 64 elements in total for one
event. An empty capture map is valid. Invalid ranges, dynamic lengths, duplicate
keys, invalid indices and references to another event's capture binding are
source-located build errors.

A scalar is an action operand. A list's `.at(literalIndex)` is a scalar operand;
its `.length` is a compile-time constant. The native `game.capture_list` API can
materialize a complete list into an exactly sized caller-owned buffer. Invalid
requests leave that buffer unchanged. Lists are not mutable JS arrays and the
current numeric-field actions do not accept a whole list as an arithmetic operand.

The builder sorts capture names and replaces them with numeric codes. C++ computes
each value from:

- the epoch/run namespace;
- the originating member's stable numeric identity, not the receiving device;
- the durable event sequence;
- the compiled event code;
- the capture code and list element index.

Clock time, arrival order, replay reason, which other captures were read, and
which branch executed do not affect a value. There is no advancing RNG state,
extra flash record or extra packet field. The operation retains only its usual
identity and numeric operation payload. Lists are evaluated element by element,
without allocating storage unless the caller requests a full list.

The epoch/identity namespace, compiled package and RNG algorithm must stay fixed
for a retained history. Reusing an epoch and member sequence for a new run reuses
the random values. Adding/renaming declarations can change sorted numeric codes,
so changing the game package requires a new run or an explicit migration. The
current runtime uses a fixed integer mixing algorithm and multiply-high range
mapping. Range buckets differ by at most one source value out of 2^32; this is a
small bounded mapping bias, not an exactly uniform rejection-sampling algorithm.
It is deterministic gameplay randomness, not a cryptographic primitive.

Setup-time initialization uses `setup.fromBundle(key)` for a named bundle value
or `setup.random.u32(min, max)` for a deterministic per-device draw. A bounded
number codec requires the full draw range to fit its bounds. The build checks
registered action graphs and omits unused static descriptions.

## Regression coverage

```sh
npm run build --prefix tet/ts
npm test --prefix tet/ts
cmake -S tet/test -B /tmp/tet-capture-tests -DTET_BUILD_RUNTIME_TESTS=OFF
cmake --build /tmp/tet-capture-tests -j4
ctest --test-dir /tmp/tet-capture-tests --output-on-failure
```

`bayou_random_tests` fixes native RNG test vectors and checks bounds, full-u32
ranges, list/scalar agreement, order independence, invalid descriptor/refusal
atomicity, context identity and admission. `bayou_capture_game_tests` builds this
actual TS source and runs generated actions through the native replica, binary
codec and Chronicler over simulated NOR. Four delivery scenarios cover normal
and reversed operation delivery, invalidated preconditions and late arrivals,
duplicate delivery, checkpoint-plus-suffix recovery, committed-prefix recovery,
unchanged captured loot, rejection of new input after death and equal wire size
with/without captures. These tests are registered in the normal CMake build.

Compiler tests check numeric lowering, capture-map reordering, type/capture scope,
limits and rejection of dynamic code, duplicate registration and casts that
attempt to claim stable effects. Native code does not infer a permanent effect
merely because its random operands are deterministic.

## Remote reconciliation

The game keeps `remoteReconciliation: "always"` because it is built by the native
reference backend (`bayou_capture_game_tests` includes the generated C++ tables), which
replays each event whole and builds only `"always"` packages: its generated
application has no final and tentative parts, no commit verdict and no judge on the
root. Its events would read the same under `"never"` without their merge actions
(every write is to the player's own fields). See [remote reconciliation](../../../docs/neighborhood-interactions.md#remote-reconciliation).
