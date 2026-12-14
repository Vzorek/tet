# State

State is what a game remembers: a player's lives, who carries the flag, the health of a boss. Each piece is in a *group*, which says who sees it, and has a *type*, which says what it can hold and how it changes.

```ts
export const game = defineGame({
  params: { strong: runtime.number({ min: 1, max: 1000 }, 200) },
  state: { global: { hp: Bounded({ min: 0, max: 1000 }, 1000) } },
});
export const altar = deviceClass({
  name: "altar",
  state: { local: { hits: number({ min: 0, max: 999 }, 0) } },
});

altar.on("hit", [altar.state.local.hits.add(1), game.state.global.hp.subtract(100)]).precondition(game.state.global.hp.atLeast(1));
```

Each altar counts its own hits. All altars together bring down one boss: its `hp` is state of the game.

## Groups

| Group | Who sees it | Who changes it | Root |
| --- | --- | --- | --- |
| `local` | its device | its device | any |
| `neighborhood` | devices near it too | its device | any |
| `global` of a class | the organizer | its device | full |
| `global` of the [game](rules.md#the-game) | the whole game | any device | any |

A name is in one group, and rules use it with that group: `altar.state.local.hits`. Of a neighbor only `neighborhood` can be read, so there the group is left out: `charger.near.state.open`. A [transaction](rules.md#messages) passes any field on in its messages, `local` too: a field others read only in a trade can stay `local`.

A class declares what each of its devices has. `defineGame` declares what there is once, the class the root plays: its `global` state is the [values of the game](#values-of-the-game), its `local` state is what only the root knows. It has no `neighborhood` state: the root is nobody's neighbor.

The [kind of root](#settings) is chosen for the whole game.

NOTE: devices read `global` state of each other only through [`all`](#other-devices).

## Types

- **`number`**, **`Flag`**, **`Sum`**, **`device`**: a number; a number from 0 to 1, which `raise` sets to 1; a number from 0 up, which `add` raises; the id of a device or none. Rules test a `Flag` and a `Sum` as numbers, and neighbors and invariants read them. A screen reads a `Flag` as true or false.
- **`oneOf(<names>, [<initial>])`**: one of a list of names, a named state, wherever a `number` goes. See [oneOf](#oneof).
- **`ring`**, **`stack`**, **`array`**: lists of numbers or devices. Only in `local`.
- **`log(<capacity>, <record>)`**: a ring of records, each with several fields, one of them maybe a `time()`. Only in
  `local`. See [log](#log).
- **Merging types**: data that many devices change at once. Tet joins their changes into one result. For the [values of the game](#values-of-the-game).

### oneOf

```ts
const ways = ["up", "right", "down", "left"] as const;
heading: oneOf(ways, "right"),        // starts at right; without a start, at the first name
winner: oneOf(teamNames),             // a list the setup gives
```

It holds the name's place in the list, from 0, at a number's width; the names stay in the build. Rules test and set
it by name: `heading.is("up")`, `heading.isNot("down")`, `heading.set("left")`, `match(heading).when("up", ...)`. Of a
list the setup gives, by what picks one of its names: `teamNames[1]`, a `setup.key` param, an `event.key` value. It is
not computed with. A screen, a JS callback and an invariant read it as the number. A name the list lacks is refused
where it is written (`placeOf` in `ts/analysis/authoring.ts`).

### log

```ts
visits: log(8, { where: { max: 30 }, when: time(), load: { max: 6 }, duty: { max: 15 } }),
visits.append({ where: router.state.id, load: truck.state.local.load, duty: game.params.duty })
visits.last().where.is(router.state.id)
```

A ring of up to `<capacity>` records: appending to a full log drops the oldest. A record's field is a number up to
its `max`, one of names (`oneOf(names)`, without a start), or `time()`: the game time, in whole seconds up to 65,535
(18 h), of the event that appends the record, which records its time for it, so that every device replaying the event
stamps the same. `append` gives every field but the time. A field of `last()` or `at(i)` is tested as a container's
element is (`is`, `isNot`, `atLeast`, `atMost`, `inBits`, `notInBits`), and is an operand; a read past the size fails
the condition.

A record is one element of the ring: its fields packed in declaration order from bit 0, each in the fewest bits of its
max, at most 32 bits in all. All ones marks an empty slot, so a record that could be all ones takes one bit more. The
routing truck's record is 5 + 16 + 3 + 4 = 28 bits, eight of them 28 B. The build refuses a value that may not fit its
field: a literal or field whose declared max is above the field's, an element of a container whose max is, or a
container's `size()` whose capacity is. A field of all 32 bits reads back unsigned, as every other does. A screen, a JS callback and the card read a record
as its packed number. The build packs and unpacks with shifts in the class's code (`log` in
`ts/analysis/device-class.ts`, `packed` in `ts/analysis/runtime-game.ts`), so devices keep it as any ring element.

`time()` is only a field of a record. A time field of its own, with tests such as passed or within, is not built.

## Who decides

Devices do not always hear each other, so two may act on different knowledge. What happens then depends on the state an event changes:

| Style | For | Who decides | Changed later |
| --- | --- | --- | --- |
| Final at once | a device's own state | the device | never, unless the [settings](#settings) say so |
| Merged | values of the game kept as [LVars](#how-a-value-is-kept) | nobody: all changes count | only grows |
| Ordered | values of the game kept as [shared values](#how-a-value-is-kept), with a full root | the device, then the root | by the root or the organizer |
| Asked | the game's state, by a request | the root, as it arrives | never |

- **Final at once**: the device tests the [condition](#conditions) with what it knows, and acts. The organizer may set it while the game is paused, and in [provisioning](sessions.md#provisioning). With `corrections: "liveCorrections"`, a merge or the organizer may change it at any time.
- **Merged**: the order does not matter, so there is nothing to disagree about.
- **Ordered**: the device acts at once. The root puts all changes in order and tests the conditions again. What fails there is a [conflict](#conflicts).
- **Asked**: the device sends a [request](rules.md#the-game) and waits. The root takes requests as they arrive, with either kind of root.

Two devices next to each other can also agree on a change of both, in a [transaction](rules.md#transactions). A trade that fails changes neither.

Use *ordered* where players should see the result at once, *asked* where it must be right the first time.

### Settings

In `definePackage`:

- **`root: "full"`**: the root follows every device. The default.
- **`root: "partial"`**: the full root with features turned off. The root decides only what it is asked, and does not follow the devices. The build refuses what needs a full root, and names it: `global` state of classes, any value of the game that is not [an LVar](#how-a-value-is-kept) (`Bounded`, `Min`, `Latest`, `atMost` of one, `observe.global` of one), merges, `autoMergeAfter`, counts of devices, invariants, `corrections: "liveCorrections"`.

A game runs the same under either kind of root as far as a partial root goes. The build never chooses the kind itself.

- **`corrections: "pausedCorrectionsOnly"`**: a device's own state is final at once, but for the organizer's corrections in a pause and values set in provisioning. The default.
- **`corrections: "liveCorrections"`**: a [merge](#merge) may change the device's own state too, and the organizer may correct a device at any time. With a full root. Otherwise as the default; see [live corrections](full-root.md#live-corrections).

- **`late: { pause }`**, and `late` of each timeline event: whether a device that hears a pause or a timeline event late plays its records again as if it had heard it at its time ([late entries](sessions.md#late-entries)). Under either root.

On one rule: the [merge](#merge) and [who applies it](#application).

## Values of the game

In the group `global` of `defineGame`. Any device changes them. Test and change them in rules as `game.state.global.<name>`.

| Type | Holds | Change | Root |
| --- | --- | --- | --- |
| `Flag()` | true, for good, once raised | `.raise()` | any |
| `Sum(<initial = 0>)` | only grows | `.add(<n>)` | any |
| `Max({ min, max }, <initial = min>)` | the largest given | `.max(<n>)` | any |
| `Min({ min, max }, <initial = max>)` | the smallest given | `.min(<n>)` | full |
| `Bounded({ min, max }, <initial = min>)` | stops at its bounds | `.add(<n>)`, `.subtract(<n>)` | full |
| `Latest({ min, max }, <initial = min>)` | the last one set | `.set(<n>)` | full |
| `keyed(<fields>, <names>)` | the fields once for each name | see [entries](#entries) | any |
| `indexed(<fields>, { count })` | the fields `count` times | see [entries](#entries) | any |

Where they are tested and changed is the same under either root: see [changing](#changing).

### How a value is kept

The build decides it for each value, by how the rules use it (`sharedBy` in `ts/analysis/device-class.ts`):

- **An LVar**: every rule only raises it (`add` of a `Sum`, `raise`, `max`) and tests it with `atLeast`. No later change makes such a test false, so nothing needs an order. Devices learn of a change as it spreads. Under either kind of root.
- **A shared value**: anything else. A `Bounded`, `Min` or `Latest`, which a change may lower; a change by a merge, which undoes what the event did; `atMost`, which a later change makes false; a read of its exact number, as `observe.global`, `total` in an invariant, or [arithmetic](rules.md#arithmetic). The root keeps these in order. A device that changes one shows the result at once. One that cannot hear the root shows the last result plus the changes it has heard of since. They are numbers, from 0 to 2147483647. Only with a full root: a partial root refuses each such use, and names it (GAME1011).

NOTE: with a full root, only a `Flag` or `Sum` of the game's `global`, which the game's own rules do not change, is kept as an LVar, also as a field of an [entry](#entries). A `Max` and a value the game's rules change are shared values there: the devices of a full root carry no other LVars (`fullRootConstruct` in `ts/analysis/game-compiler.ts`).

### Entries

```ts
const teamNames = setup.names({ min: 2, max: 8 });

export const game = defineGame({ state: { global: {
  teams: keyed({ points: Sum() }, teamNames),
  bases: indexed({ taken: Flag() }, { count: 4 }),
} } });

const player = deviceClass({ name: "player", params: { team: setup.key(teamNames) } });
player.on("score", game.state.global.teams.get(player.params.team).points.add(1));
player.on("take", game.state.global.bases.get(2).taken.raise());
```

- **Fields**: values of the game of the types above. Each is kept as the same field declared on its own, with the same uses, would be, under either root: an LVar of a slot an entry, or a shared value for each entry (`declareNested` in `ts/analysis/device-class.ts`). With a partial root, each starts empty: `Max` takes only its range.
- **Names**: a list, as `["red", "blue"] as const`, or `setup.names({ min, max })`, which the setup gives. At most 16: a `setup.names` list here allows at most 16 names, though elsewhere one may hold up to 32.
- **Count**: a number, or `setup.number({ min, max })`. At most 16.
- **`.get(<key>)`**: an entry. `<key>` is one of the names, as `teamNames[1]`, an index, a `setup.key(<names>)` param, or on the root a value of a request or input declared `event.key(<names>)`. With fixed names, also `teams.red`.
- The build refuses a name or index that a setup may not have: `teamNames[5]` when a setup may give only 2 names.
- Not set whole. Only in the game's `global`.
- **In a device adapter**: as in the rules, `game.state.global.teams.get(1).points.get()`, `teams.red`, and `teams.entries()`, each entry with its name, the setup's for a `setup.names` list ([screens](screens.md#the-devices-state)).

NOTE: the names of `setup.names` are the setup's. The setup gives `min` to `max` different names of 1 to 32 bytes, and every `setup.key` value is one of them.

### Changing

In the action of `on` an event, an input or a timer; in a device also of `every`, `onEnter` and `onLeave`; on the root also of a request's rule. Under either kind of root.

`n` is a number, a param, a field of the device's own state, or a value the event recorded, such as its input. One event makes at most 4 changes, in a JS callback too: a callback that makes a fifth stops the game on the device (`Write::max_game_parts`). The device's own values that `all` reads go into the same write, at most 4 more (`Write::max_parts`, 8), so a write that is made can always be read.

Not in a reaction to a timeline event, since every device reacts: change the value in the game's rule that sends it. Not in a guest class. Not in the two halves of a transaction, but beside it: `[transaction(...), game.state.global.hp.add(1)]`. The same holds for tests.

The rest of this page, up to the changes by the organizer, is about a full root.

### Testing

- **`.atLeast(<n>)`**, **`.atMost(<n>)`**: in a [condition](#conditions), or in the `when` of a `guards()`.

NOTE: there is no `is`, and `match()` takes no value of the game.

NOTE: `.atMost(<n>)` makes the value a shared value, so a partial root has only `.atLeast(<n>)`: an LVar only grows, and a device may not have heard it grow.

NOTE: a request's rule tests a value as the root knows it when the request arrives, and is never judged again.

### Reading

- **In an action**: `observe.global(<value>)` is the number the device shows, recorded with the event. It makes the value a [shared value](#how-a-value-is-kept), so it needs a full root.

  ```ts
  export const scout = deviceClass({
    name: "scout",
    state: { local: { seen: number({ min: 0, max: 1000 }, 0) } },
  });

  scout.on("look", scout.state.local.seen.set(observe.global(game.state.global.hp)));
  ```

- **In a JS callback**: an input of the event gives the number, `api.<operation>.<value>` changes it.

  ```ts
  const look = scout.input("peek", { hp: observe.global(game.state.global.hp) });
  scout.on(look, run(({ inputs, api }) => api.add.hp(inputs.hp > 500 ? 1 : 5)));
  ```

- **In a device adapter**: `game.state.global.hp.get()`, once the adapter names the game ([screens](screens.md#the-devices-state)). The screen follows a change within a second.
- **In an invariant**: `state.hp` in one of the game, `game.state.global.hp` in `total` and the like.

### Order

Changes are in the order of the session's clock, which runs on while the game is paused. A change heard late takes its place in the past.

NOTE: so a value can still change until the root has heard every device. Let only the root declare who won.

NOTE: the clocks of two devices can differ by a second. Closer changes may be swapped.

## Other devices

`<class>.all` is every device of a class that has been heard of, itself included. A device that is off counts with its last values, so how many there should be comes from the setup.

```ts
export const artefact = deviceClass({
  name: "artefact",
  state: { global: { charged: number({ min: 0, max: 1 }, 0) } },
});
const charged = artefact.all.where(artefact.state.global.charged.atLeast(1)).count();

artefact.every(seconds(1), guards().when(game.state.global.unlocked.atMost(0), game.state.global.unlocked.raise()))
  .precondition(charged.atLeast(game.params.artefacts));
```

The portals unlock once every artefact is charged.

- **`.where(<test>)`**: those whose values pass `atLeast`, `atMost` or `is` of a number, alone or in `all(...)`.
- **`.count()`**, **`.sum(<field>)`**, **`.max(<field>)`**, **`.min(<field>)`**: how many, or of a number in the class's `global` state. With none: 0, the field's minimum for `max`, its maximum for `min`.
- **`.atLeast(<n>)`**, **`.atMost(<n>)`**: tests of them, in a [condition](#conditions) or in the `when` of a `guards()`. `n` is a number, a param or a value the event recorded.
- **`<class>.all`** or **`.where(<test>)`** alone: a condition that there is one.

They read the numbers in the class's `global` state: at most 4 bytes of them, 1 for a number up to 255, 2 up to 65535, else 4. Each device of the class writes them, as it joins and when they change, like a change of a [value of the game](#values-of-the-game).

With a full root. Not in a postcondition, a reaction, a request's or transaction's rule, or a guest class.

NOTE: a device changes nobody's values but its own. At most one change a device every 30 seconds, of values of the game and its own together, keeps the radio below 75 % at 100 devices.

## Conditions

The device tests a condition before it acts, whatever the style. With values of the game and counts of devices, the root tests it again.

### `.precondition(<test>, [<merge>], [<application>])`

Must hold for the event to happen.

### `.postcondition(<test>, [<merge>], [<application>])`

Must hold after the event's own changes, or the event does not happen at all. Tests only values of the game, against a number, a param or an input. After `on` an event, an input or a timer, and after `every`.

```ts
altar.on("spare", game.state.global.hp.subtract(100)).postcondition(game.state.global.hp.atLeast(1));
```

A hit that must not kill.

A rule has at most one of each; `all(...)` joins several tests.

## Conflicts

Only with values of the game or counts of devices, and a full root. The device tests the value it shows. The root tests again, with the value there was when the event happened. If the test fails there, the event is a conflict.

> The boss has 100 left. Two altars hit it, out of reach of each other. On both, the test holds. The root puts the hits in order: the first leaves 0, so the second is a conflict.

> At 10:00 an artefact sees 10 charged and unlocks. At 10:20 a device comes back: it lost its charge at 9:50. The root puts that in its place. At 10:00 there were 9, so the unlock is now a conflict.

A conflict stands, and is listed for the organizer, unless a merge says otherwise. Conflicts come and go: a change heard late can make a test fail, or hold again.

NOTE: the root tests again only the values of the game and the counts of devices in `precondition` and `postcondition`. Tests of the device's own state count as they were. So do those in `guards()`, which choose what the event does. With `corrections: "pausedCorrectionsOnly"`, a merge never undoes a device's own state; only the organizer changes it, in a pause or in provisioning.

### `<merge>`

What happens in place of the conflict: changes of values of the game, or `[]` for nothing.

```ts
altar.on("heal", game.state.global.hp.add(100)).precondition(game.state.global.hp.atMost(500), [], "auto");
```

A heal only for a badly hurt boss. If it turns out that it was not, the heal is taken back.

- The event and its merge change only values of the game: no own state, no JS callback, no timer. With `corrections: "liveCorrections"`, both may change the device's own state too: the merge on the device, when it applies.
- The merge has no `guards()` or `match()`, and at most 4 changes. Its amounts are numbers, params or inputs.
- A rule has one merge. The condition without it then tests no value of the game.
- Not for `every`.

### `<application>`

Who applies the merge.

- **`"manualHighSeverity"`**: the organizer, who is warned. The default.
- **`"manualLowSeverity"`**: the organizer, who finds it in the list.
- **`"auto"`**: the root, two minutes after the event, or as long as `autoMergeAfter` in `definePackage` says: `autoMergeAfter: seconds(30)`, whole seconds from 1 s to 24 h. The organizer can still decide otherwise. A device refuses a package whose delay is outside that (`decode_package_index`), as 0 would settle every merge at once and one near 2^32 ms wraps the root's clock arithmetic.

## Changes by the organizer

On the [admin page](admin.md), while the game runs:

- **Values of the game**: *Game values* sets one. That overrides what happened before it, also what is heard later.
- **Conflicts**: the bell lists them. *Fix* applies the rule's merge, *Keep* leaves the event as it is.
- **Runtime params**: *Game values* sets the `runtime` params:

  ```ts
  altar.on("slam", game.state.global.hp.subtract(game.params.strong)).precondition(game.state.global.hp.atLeast(1));
  ```

  An event counts with the param as its device knew it then.

## See

- [Rules](rules.md): events, conditions, requests, transactions.
- [Screens](screens.md): showing state; `run()`.
- [Errors](errors.md): what the build refuses, and the limits.
- The example games `raid-boss` (full root) and `flag-race` (partial root), in `ts/games/`.
