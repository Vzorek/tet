# Device class stress games

Each project exports a game, a player and a station. The milestones are
values of the game. Player and station events have their own mutable
state and owner link. The setup bundles supply one root setting and a team or
location identifier for the two other classes. All bundle values may be set to
`1` for the supplied workloads. The player and station also draw their own
setup-seeded skill or production yield.

The principal mutable operations take recorded input and deterministic random
draws in the same event. Examples below list the words in payload order,
excluding the operation code. Each event's guard tests only its own device's
state, so it is final on the device. The explicit milestone events are
unconditional changes of values of the game and have their own opcode.

| Project | Mechanics | Principal event and example recorded inputs |
| --- | --- | --- |
| `survival` | Fuel, health and water consumption, scavenging and crafting, team caches, station purification and treatment, and root storm and relief state. | `player.explore` takes fuel cost and two supply counts (`3, 2, 1`). Three seeded loot draws add ore, food and scrap. |
| `territory` | Mining, hauling, claims and patrols, factory components and machine exports, and root market, infrastructure and rail milestones. | `station.fabricate` takes ore cost and two component counts (`4, 2, 3`). A random bonus adds one to three components. |
| `quest` | Route surveys, equipment repairs, shared rations, energy and relief logistics, and station task assignment. | `player.completeQuest` takes energy cost, 21 manifest counts, reputation and reward. The example uses `4`, 21 counts of `1`, then `2, 5`. Three bonus draws augment the reward. All 24 input words affect admission or state. The turn-in records both total delivered cargo and the item-category counts. |

All three projects build into runtime packages (`stress-games.test.ts`). Its
boundary tests check that out-of-range definitions emit errors without output, and
cover 32 events and scalar fields and 8 monotonic fields per class, a 96-byte
payload and 64 combined capture elements or flattened updates.

## Deferred rules and DSL questions

A scalar predicate reads its own device-class state or params on the left side.
A predicate threshold can be a literal, a capture or another numeric field on
that owner. Visibility determines who can receive a field and does not permit a
script on another owner to read it in a predicate or update. For example, a
survivor who should be prevented from exploring during the root storm would need
a cross-owner predicate (the compiler rejects the following rule):

```ts
player.on("exploreDuringAlert", explorationFinds).precondition(game.state.local.stormLevel.atLeast(25), explorationFinds);
```

Which revision of the root weather belongs in the player's decision? The fixture models storm effects with a root warning and
separate named player/station hazard events. An external scenario may deliver
those inputs together.

Territory production and quest acceptance each check one scalar resource. The
DSL cannot check multiple stock balances in the same registration. For example,
the following predicate expression has no public combinator and lowering
rejects the JavaScript logical expression:

```ts
station.state.local.ore.atLeast(recipe.recipeOre) && station.state.local.energy.atLeast(10)
```

Should secondary resources gate admission independently? The factory spends ore for fabrication. Energy powers a separate
maintenance event. The quest's 21-slot list is a recorded delivery manifest.
Checking all slots against inventory balances or validating a shared turn-in
across a player and a station would require additional dependency and
coordination semantics.

A permanent registration permits one flag raise or counter increment. The
following atomic milestone combination is rejected by the compiler:

```ts
station.on("completeRailShipment", sequence(game.state.global.shipmentsDelivered.add(1), game.state.global.railLinkOpen.raise()));
```

A threshold on a value of the game cannot drive a conditional flag raise in
the public device class API. The root's `commissionRail` and `openSanctuary`
milestones are explicit inputs. If those decisions should depend on completion
counts, decide whether the evidence is the currently visible count or a
stability proof for the contributing operations.

Numeric addition honors declared bounds and clamps to them. The accumulators
used for the principal workloads use wider bounds to exercise many events.

The three games declare `corrections: "liveCorrections"`, which changes nothing
here: none of their events has a merge ([live
corrections](../../../docs/full-root.md#live-corrections)).
