# Native DeviceClass stress games

Each project exports a singleton root, a player and a station. The root owns the
milestones in the environmental state. Player and station events have their own mutable
state and owner link. The setup bundles supply one root setting and a team or
location identifier for the two other classes. All bundle values may be set to
`1` for the supplied workloads. The player and station also draw their own
setup-seeded skill or production yield.

The principal mutable operations take recorded input and deterministic random
draws in the same event. Examples below list the words in payload order,
excluding the operation code. Each admitted event retains its recorded or drawn
effects if replay finds its original resource guard false. The fixture clamps
the debit to available stock in that case, modeling an already delivered action
whose full resource expenditure can no longer be accounted for. The explicit
milestone events are unconditional contributions and have their own opcode.

| Project | Mechanics | Principal event and example recorded inputs |
| --- | --- | --- |
| `survival` | Fuel, health and water consumption, scavenging and crafting, team caches, station purification and treatment, and root storm and relief state. | `player.explore` takes fuel cost and two supply counts (`3, 2, 1`). Three seeded loot draws add ore, food and scrap. An earlier `player.drainFuel` forces replay to clamp the debit while retaining the loot, camp supplies and survey count. |
| `territory` | Mining, hauling, claims and patrols, factory components and machine exports, and root market, infrastructure and rail milestones. | `station.fabricate` takes ore cost and two component counts (`4, 2, 3`). A random bonus adds one to three components. An earlier `station.seizeOre` forces a clamped debit while retaining all production. |
| `quest` | Route surveys, equipment repairs, shared rations, energy and relief logistics, and station task assignment. | `player.completeQuest` takes energy cost, 21 manifest counts, reputation and reward. The example uses `4`, 21 counts of `1`, then `2, 5`. Three bonus draws augment the reward. All 24 input words affect admission or state. The turn-in records both total delivered cargo and the item-category counts. An earlier `player.blackout` leaves those credits intact while forcing a clamped debit. |

All three projects generate `game.hpp` and `game.js` with the native compiler.
The TypeScript tests assert that the mutable guard emits `GAME1001` as a
warning and that out-of-range definitions emit errors without output. The
boundary tests cover 32 events, scalar fields and monotonic targets per class,
24 recorded input words and 64 combined capture elements or flattened updates.

For publication, resolve the scalar operand code through the generated binding
array. For example, `player::field_bindings[player::state::field_ore - 1]`
supplies the owner class and schema field code. The schema numbering includes
monotonic targets, so interleaved declarations can shift a schema field code
relative to its scalar operand code. Target operands index `target_bindings`.

## Deferred rules and DSL questions

A scalar predicate reads its own device-class state or info on the left side.
A predicate threshold can be a literal, a capture or another numeric field on
that owner. Visibility determines who can receive a field and does not permit a
script on another owner to read it in a predicate or update. For example, a
survivor who should be prevented from exploring during the root storm would need
a cross-owner predicate (the compiler rejects the following registration):

```ts
player.registerEvent(
  "exploreDuringAlert", exploration, root.state.stormLevel.atLeast(25),
  explorationFinds, explorationFinds,
);
```

Which revision of the root weather belongs in the player's local admission and
replay decision? The fixture models storm effects with a root warning and
separate named player/station hazard events. An external scenario may deliver
those inputs together.

Territory production and quest acceptance each check one scalar resource. The
DSL cannot check multiple stock balances in the same registration. For example,
the following predicate expression has no public combinator and lowering
rejects the JavaScript logical expression:

```ts
station.state.ore.atLeast(recipe.recipeOre) && station.state.energy.atLeast(10)
```

Should secondary resources gate admission independently, and should
reconciliation prioritize preserving exported items or preserving the full set
of debits? The factory spends ore for fabrication. Energy powers a separate
maintenance event. The quest's 21-slot list is a recorded delivery manifest.
Checking all slots against inventory balances or validating a shared turn-in
across a player and a station would require additional dependency and
coordination semantics.

A permanent registration permits one flag raise or counter increment. The
following atomic milestone combination is rejected by the compiler:

```ts
station.registerEvent(
  "completeRailShipment",
  sequence(root.state.shipmentsDelivered.add(1), root.state.railLinkOpen.raise()),
);
```

A threshold on the environment count cannot drive a conditional flag raise in
the public DeviceClass API. The root's `commissionRail` and `openSanctuary`
milestones are explicit inputs. If those decisions should depend on completion
counts, decide whether the evidence is the currently visible count or a
stability proof for the contributing operations.

Numeric addition honors declared bounds and fails transactionally on overflow.
The resource debits in the replay examples clamp at zero. The accumulators used
for the principal replay workloads use wider bounds to exercise many events.

## Remote reconciliation

The three games keep `remoteReconciliation: "always"` because they are built by the
native reference backend for the benchmarks (`bayou_benchmark_*`), which replays each
event whole and builds only `"always"` packages: its generated application has no
final and tentative parts, no commit verdict and no judge on the root. See [remote
reconciliation](../../../docs/neighborhood-interactions.md#remote-reconciliation).
