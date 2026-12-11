# State

State is what a game remembers: a player's lives, who carries the flag, the health of a boss. Each piece is in a *group*, which says who sees it, and has a *type*, which says what it can hold and how it changes.

```ts
export const boss = deviceClass({
  name: "boss",
  singleton: true,
  state: { global: { hp: Bounded({ min: 0, max: 1000 }, 1000) } },
});
export const altar = deviceClass({
  name: "altar",
  state: { local: { hits: number({ min: 0, max: 999 }, 0) } },
});

altar.on("hit", [altar.state.local.hits.add(1), boss.state.global.hp.subtract(100)]).precondition(boss.state.global.hp.atLeast(1));
```

Each altar counts its own hits. All altars together bring down one boss.

## Groups

| Group | Who sees it | Who changes it | Root |
| --- | --- | --- | --- |
| `local` | its device | its device | any |
| `neighborhood` | devices near it too | its device | any |
| `global` | the whole game | its device; a [shared value](#shared-values): any device | full |
| `environment` | the whole game | any device | partial |

A name is in one group, and rules use it with that group: `altar.state.local.hits`. Of a neighbor only `neighborhood` can be read, so there the group is left out: `charger.near.state.open`.

State that any device changes belongs to the game. Declare it in the class marked `singleton`; every other class declares what each of its devices has.

The [kind of root](#settings) is chosen for the whole game.

NOTE: of `global` state, other devices read only numbers of the `singleton` class, and not even those in a game with timeline events or runtime params. Use a [shared value](#shared-values).

## Types

- **`number`**, **`Flag`**, **`GCounter`**, **`device`**: a number; true, for good, once raised; a number that only grows; the id of a device or none.
- **`ring`**, **`stack`**, **`array`**: lists of numbers or devices. Only in `local`.
- **Merging types**: data that many devices change at once. Tet joins their changes into one result. For [shared values](#shared-values) and [environment values](#environment-values).

NOTE: rules cannot test a device's own `Flag` or `GCounter`, and with a full root its neighbors cannot read one. Use a number.

## Who decides

Devices do not always hear each other, so two may act on different knowledge. What happens then depends on the state an event changes:

| Style | For | Who decides | Changed later |
| --- | --- | --- | --- |
| Final at once | a device's own state | the device | never, unless the [settings](#settings) say so |
| Merged | environment values | nobody: all changes count | only grows |
| Ordered | shared values | the device, then the root | by the root or the organizer |
| Asked | anything the root's class keeps | the root, before it happens | never |

- **Final at once**: the device tests the [condition](#conditions) with what it knows, and acts. With `remoteReconciliation: "always"`, this state is *ordered* too.
- **Merged**: the order does not matter, so there is nothing to disagree about.
- **Ordered**: the device acts at once. The root puts all changes in order and tests the conditions again. What fails there is a [conflict](#conflicts).
- **Asked**: the device sends a [request](rules.md#the-root) and waits. The root takes requests as they arrive. With a partial root.

Two devices next to each other can also agree on a change of both, in a [transaction](rules.md#transactions).

Use *ordered* where players should see the result at once, *asked* where it must be right the first time.

### Settings

In `definePackage`:

- **`root: "partial"`**: the root decides only what it is asked. Has environment values and requests.
- **`root: "full"`**: the root follows every device. Has global state and shared values. Without `root`, the build chooses by what the game uses.
- **`remoteReconciliation: "never"`**: a device's own state is final at once. The default.
- **`remoteReconciliation: "always"`**: the root orders that too, and may undo whole events. Each `on` of a device then needs a [merge](#merge), which may change its own state. With a full root; without shared values and transactions.

On one rule: the [merge](#merge) and [who applies it](#application).

## Environment values

In the group `environment`, with a partial root. They only grow, and devices learn of a change as it spreads.

- **`Flag()`**: `.raise()`
- **`GCounter(<initial = 0>)`**: `.add(<n>)`
- **`Max({ min, max }, <initial = min>)`**: `.max(<n>)`
- **`KeyedCounter("<name>")`**: a counter for each value of the `setup` param of that name, at most 16, such as points per team. `.add(<key>, <n>)`; `.at(<key>)` is one of them.

Test with `.atLeast(<n>)`. Read in an action with `observe.environment(<value>)`, or `(<value>, <key>)`.

## Shared values

In the group `global` of the singleton class, with a full root, and not `remoteReconciliation: "always"`. A shared value is data of a merging type that any device changes and the root keeps in order.

A device that changes it shows the result at once. One that cannot hear the root shows the last result plus the changes it has heard of since.

These types are numbers, from 0 to 2147483647:

- **`Bounded({ min, max }, <initial = min>)`**: stops at its bounds. `.add(<n>)`, `.subtract(<n>)`
- **`Sum(<initial = 0>)`**: only grows. `.add(<n>)`
- **`Max({ min, max }, <initial = min>)`**: the largest given. `.max(<n>)`
- **`Min({ min, max }, <initial = max>)`**: the smallest given. `.min(<n>)`
- **`Latest({ min, max }, <initial = min>)`**: the last one set. `.set(<n>)`

### Changing

In the action of `on` an event, an input or a timer; in a device also of `every`, `onEnter` and `onLeave`.

`n` is a number, a param, a field of the device's own state, or a value the event recorded, such as its input. One event makes at most 4 changes.

Not in a reaction to a timeline event, in the rule of a request, or in a guest class. Not in the two halves of a transaction, but beside it: `[transaction(...), boss.state.global.hp.add(1)]`.

### Testing

- **`.atLeast(<n>)`**, **`.atMost(<n>)`**: in a [condition](#conditions), or in the `when` of a `guards()`.

NOTE: there is no `is`, and `match()` takes no shared value.

### Reading

- **In an action**: `observe.global(<value>)` is the number the device shows, recorded with the event.

  ```ts
  export const scout = deviceClass({
    name: "scout",
    state: { local: { seen: number({ min: 0, max: 1000 }, 0) } },
  });

  scout.on("look", scout.state.local.seen.set(observe.global(boss.state.global.hp)));
  ```

- **In a JS callback**: an input of the event gives the number, `api.<operation>.<value>` changes it.

  ```ts
  const look = scout.input("peek", { hp: observe.global(boss.state.global.hp) });
  scout.on(look, run(({ inputs, api }) => api.add.hp(inputs.hp > 500 ? 1 : 5)));
  ```

- **In a device adapter**: `game.global.hp.get()`. The screen follows a change within a second.
- **In an invariant**: `state.hp` in one of the singleton class, `boss.state.global.hp` in `total` and the like.

### Order

Changes are in the order of the run's clock, which runs on while the game is paused. A change heard late takes its place in the past.

NOTE: so a value can still change until the root has heard every device. Let only the root declare who won.

NOTE: the clocks of two devices can differ by a second. Closer changes may be swapped.

## Conditions

The device tests a condition before it acts, whatever the style. With shared values, the root tests it again.

### `.precondition(<test>, [<merge>], [<application>])`

Must hold for the event to happen.

### `.postcondition(<test>, [<merge>], [<application>])`

Must hold after the event's own changes, or the event does not happen at all. Tests only shared values, against a number, a param or an input. After `on` an event, an input or a timer, and after `every`.

```ts
altar.on("spare", boss.state.global.hp.subtract(100)).postcondition(boss.state.global.hp.atLeast(1));
```

A hit that must not kill.

A rule has at most one of each; `all(...)` joins several tests.

## Conflicts

Only with shared values. The device tests the value it shows. The root tests again, with the value there was when the event happened. If the test fails there, the event is a conflict.

> The boss has 100 left. Two altars hit it, out of reach of each other. On both, the test holds. The root puts the hits in order: the first leaves 0, so the second is a conflict.

A conflict stands, and is listed for the organizer, unless a merge says otherwise. Conflicts come and go: a change heard late can make a test fail, or hold again.

NOTE: the root tests again only the shared values in `precondition` and `postcondition`. Tests of the device's own state count as they were. So do those in `guards()`, which choose what the event does.

### `<merge>`

What happens in place of the conflict: changes of shared values, or `[]` for nothing.

```ts
altar.on("heal", boss.state.global.hp.add(100)).precondition(boss.state.global.hp.atMost(500), [], "auto");
```

A heal only for a badly hurt boss. If it turns out that it was not, the heal is taken back.

- The event and its merge change only shared values: no own state, no JS callback, no timer.
- The merge has no `guards()` or `match()`, and at most 4 changes. Its amounts are numbers, params or inputs.
- A rule has one merge. The condition without it then tests no shared value.
- Not for `every`.

### `<application>`

Who applies the merge.

- **`"manualHighSeverity"`**: the organizer, who is warned. The default.
- **`"manualLowSeverity"`**: the organizer, who finds it in the list.
- **`"auto"`**: the root, two minutes after the event. The organizer can still decide otherwise.

## Changes by the organizer

On the [admin page](admin.md), while the game runs:

- **Shared values**: *Game values* sets one. That overrides what happened before it, also what is heard later.
- **Conflicts**: the bell lists them. *Fix* applies the rule's merge, *Keep* leaves the event as it is.
- **Runtime params**: *Game values* sets the amounts a game lets the organizer change:

  ```ts
  const game = defineGameParams({ strong: runtime.number({ min: 1, max: 1000 }, 200) });

  altar.on("slam", boss.state.global.hp.subtract(game.params.strong)).precondition(boss.state.global.hp.atLeast(1));
  ```

  An event counts with the param as its device knew it then.

## See

- [Rules](rules.md): events, conditions, requests, transactions.
- [Screens](screens.md): showing state; `run()`.
- [Errors](errors.md): what the build refuses, and the limits.
- The example games `raid-boss` (shared values) and `flag-race` (environment values), in `ts/games/`.
