# Rules

A game has *device classes*: the roles that devices play, such as player or charger. A class has [state](state.md), params and rules. A rule says what its devices do when something happens. What belongs to no device belongs to the [game](#the-game).

```ts
export const game = defineGame({ params: { price: runtime.number({ min: 1, max: 100 }, 10) } });

export const player = deviceClass({
  name: "player",
  params: { team: setup.number({ min: 0, max: 1 }, { values: { red: 0, blue: 1 } }) },
  state: {
    local: {
      gold: number({ min: 0, max: 500 }, 20),
      potions: number({ min: 0, max: 5 }, 0),
    },
    neighborhood: { power: number({ min: 0, max: 100 }, 50) },
  },
});

player.on("jump", player.state.neighborhood.power.subtract(10)).precondition(player.state.neighborhood.power.atLeast(10));
```

A player's button `jump` costs 10 power. With less, nothing happens.

Rules run when the game is built, once, to describe the game. So `if` and `&&` cannot look at state: use `guards()`, `all()` or [JavaScript](screens.md#javascript-in-rules).

## Classes

### `deviceClass({ name, guest, params, physical, state })`

Only `name` is needed, unlike any other in the game, and not `game`.

- **`guest: true`**: a class of [cards](cards.md).
- **`physical`**: readings of buttons and sensors, such as `{ trigger: physical.Flag() }`. See [screens](screens.md#readings).

### Params

Numbers that rules read and do not change: `player.params.team`.

- **`setup.number([range], [{ values }])`**, **`setup.Flag()`**: given to each device before the session, by a [setup](setups.md). `values` names them for the organizer.
- **`setup.key(<names>)`**: one of a list of names, as `["red", "blue"] as const` or a `setup.names({ min, max })`, which the setup gives for the whole game. It picks an [entry](state.md#entries).
- **`setup.random.u32(<min>, <max>)`**: drawn for each device as the session starts.
- **`setup.number(range, setup.fromIdentifier(<name>, { values }))`**: from the device's identifier, or a card's colour.
- **`setup.fromIdentifier(<name>, <names>)`**: the position of the device's name in a list of `setup.names`, which the setup tool writes in its row.
- **`setup.graph(<names>, { edges: { max } })`**: a fixed network between the names of a list, which the setup gives as pairs, `["A-B", "B-C"]`; each link works both ways. Keep it in a variable. `<graph>.neighbours(<node>)`, where `<node>` is `setup.fromIdentifier(<name>, <names>)`, starts a field with a bit for each name linked to the device: `links: number(network.neighbours(router))`, tested with `last.inBits(router.state.links)` ([setups](setups.md#graphs)).
- **`runtime.number(range, <value>)`**, **`runtime.Flag(<value>)`**: the organizer can change it during the session.
- **`literal.number(<n>)`**: fixed in the game.

Params of the [game](#the-game) are for all classes: `game.params.price`.

State can also begin from a `setup` value: `number(setup.number({ min: 1, max: 9 }))`.

NOTE: two setup values with one name are one value, also in different classes.

### `definePackage({ classes, adapters, ... })`

What the game consists of: `export default definePackage(...)`. Other settings: [`root`](state.md#settings), `"full"` unless it says `"partial"`, [`corrections`](state.md#settings), [`neighborhood`](#distance), `deviceTypes`, `invariants`, `expectedHours` (how long you expect a session to last; 8 if not given), [`autoMergeAfter`](state.md#application), [`schedule`](#schedule), `late: { pause }` (what a device that hears a pause late does: `"now"`, `"atItsTimeIfAlone"` or `"atItsTime"`; [late entries](sessions.md#late-entries)).

## When

### `<class>.on(<event>, <action>)`

- **`"name"`**: a [device adapter](screens.md) says it happened.
- **`<class>.input("name", { ... })`**: the same, with values: `event.u32(<min>, <max>)`, `event.key(<names>)`, `event.device()`, `event.list(<length>, <element>)`.
- **`<class>.timer("name")`**: a timer ran out.
- **a timeline event or a request**: see [the game](#the-game).

```ts
const pay = player.input("pay", { amount: event.u32(1, 50) });
player.on(pay, player.state.local.gold.subtract(pay.amount)).precondition(player.state.local.gold.atLeast(pay.amount));
```

### `<class>.every(<period>, <action>)`

Again and again, at the multiples of the period in game time. `seconds(5)` and `minutes(2)` are periods, and so is a number of ms; at least 100 ms. The period is fixed in the game: not a param, and no setup or organizer changes it. Nothing happens while the game is paused. The game's `every` runs on the root.

`{ maxMerge }`, as a third argument: the longest span of game time one merged run of firings covers (firings that change only the device's own state are journaled together, under either kind of root, unless the journal is full; a power cut loses what the open run did, up to this span, which is accepted, see [storage](storage.md)). From the period through the longer of the period and `seconds(10)`; that is the default.

A tick under a second apart is a warning, `GAME1025`: each firing is a journal record, and the build tells how many hours of them a journal holds. A tick that changes a value other devices hear also sends each firing by radio. See [storage](storage.md#the-journal).

### `<class>.onEnter(<reach>, <action>)`, `<class>.onLeave(<reach>, <action>)`

A device of a class [comes near or goes away](#devices-near-each-other).

NOTE: when two devices of one class meet, only the one with the lower id runs the rule. The same goes for an `every` that names its own class. To change the other one too, start a [transaction](#transactions): its `response` runs on the other device.

### Timers

- **`<timer>.start(<delay>)`**: at least a second, or a param. Starting again begins anew.
- **`<timer>.cancel()`**

A timer's rule has one chance, when the timer runs out. If its precondition fails then, no arm of its `guards` or `match` holds, or its action does not fit (a full `stack`, a transaction's request past a field's limit), the timer is spent: the rule does not run later, when the condition comes to hold. To go on without it, give the action an `else`, or start the timer again.

What passes by itself only holds the rule up, and it runs right after: a pause, a test that a trade's held part leaves open ([transactions](#transactions)), numbers such a part reserves, 64 requests the root has not acknowledged. So does, until the state lets it run, an action refused by its [postcondition](state.md#postconditiontest-merge-application) or inside a [JS callback](screens.md#javascript-in-rules).

```ts
const rest = player.timer("rest");
player.on("sleep", rest.start(seconds(30)));
player.on(rest, player.state.neighborhood.power.set(100));
```

## What

An action changes state: `<field>.<change>(...)`. An array of actions is done as a whole or not at all.

- **number**: `set`, `add`, `subtract`. They stop at the field's limits, except in a [transaction](#transactions)'s halves, where a change past a limit refuses the trade. `addClamped` and `subtractClamped` add and subtract but stop at the limits there too: `charge.subtractClamped(drain)` empties what holds less than `drain`. Whichever the change, one that eats into what open transactions hold back fails the action.
- **`Flag`**: `raise`. **`Sum`**: `add`.
- **`device`**: `set`, `clear`.
- **`oneOf`**: `set(<name>)`, by name ([oneOf](state.md#oneof)).
- **`ring`**, **`stack`**: `append`, `pop`, `clear`. A full ring forgets its oldest; a full stack refuses the event. **`array`**: `set(<index>, <value>)`.
- **`log`**: `append({ <field>: <amount>, ... })`, every field but its `time()`, which the event's game time stamps; `pop`, `clear` ([log](state.md#log)).

An amount is a number, a field, a param or an input.

NOTE: every amount is read before the event. `[x.add(1), y.set(x)]` sets `y` to the old `x`.

### Arithmetic

A number may be computed from others, wherever a number goes into a rule: a number's `set`, `add`, `subtract`, `addClamped` and `subtractClamped`, a test's `atLeast`, `atMost`, `is` and `isNot`, and a message's `event.u32(<min>, <max>, <value>)`.

```ts
import { plus, minus, times, div, mod, least, most, clamp } from "../authoring.js";

const room = minus(box.state.local.stock.max, box.state.local.stock);
box.on("restock", box.state.local.stock.add(least(room, 5)));
```

- **`plus(a, b)`**, **`minus(a, b)`**, **`times(a, b)`**, **`div(a, b)`**, **`mod(a, b)`**, **`least(a, b)`**, **`most(a, b)`**, **`clamp(x, lo, hi)`**: each operand a literal, a field, a param, an input, a message entry or another of these. `clamp` is `most(lo, least(x, hi))`.
- **`<field>.min`**, **`<field>.max`**: a number field's or param's declared limits, numbers the build fixes.
- **How it computes**: as C does, in a wide signed number, so `minus(2, 5)` is -3 and `plus(minus(2, 5), 4)` is 1. `div` truncates toward zero, `mod` takes the sign of `a`, and both are 0 when `b` is 0. Past ±2⁶³ a result stops there. Devices compute it in a double, exact for whole numbers up to 2⁵³, which only `times` of large numbers passes; every device computes the same.
- **It never stops at a limit or refuses**: the target does, by its own rules. A write stops at its field's limits in a rule and refuses the trade in a transaction's half, as any write does; a negative `add` takes and a negative `subtract` gives; a `set` below 0 is below the minimum. A test compares the numbers as they are: `atLeast(minus(a, b))` with `b` the greater holds for any field. A message entry stops at its `min` and `max`.
- **A field read here is read exactly**, as `atMost` reads it: a value of the game in arithmetic is a shared value ([how a value is kept](state.md#how-a-value-is-kept)).

The build refuses it elsewhere: in a container's or a log's writes, a value of the game's changes, a timer, a request's data or a runtime param, and in a test of a value of the game or of a container's members. Only a class whose code computes carries the arithmetic ([only what a game uses](architecture.md#only-what-a-game-uses)).

### Chance

`random.capture({ roll: random.u32(1, 6) })` draws when the event happens. In an event with inputs, put the `random.u32` among them.

```ts
const dice = random.capture({ roll: random.u32(1, 6) });
player.on("dig", player.state.local.gold.add(dice.roll));
```

## If

### `.precondition(<test>)`

If it does not hold, nothing happens. For `on` and `every`; in `onEnter` and `onLeave`, use `guards()`. [More](state.md#conditions) about conditions, and what they do to values of the game.

- **number**: `atLeast`, `atMost`, `is`, `isNot`.
- **`device`**: `is`, `isNot`, `present()`, `absent()`.
- **`Flag`**, **`Sum`** of the device: as numbers; a `Flag` is 0 or 1. A `Flag` param has no test.
- **lists**: `size()`, `at(<index>)` and `last()` to test, `has(<value>)`. An element is tested as a number, and also with `inBits(<mask>)`, which holds when bit `<element>` of the mask is 1, and `notInBits(<mask>)`, when it is 0: `visits.last().notInBits(router.state.links)`. An element of 32 or more is in no mask.
- **`all(<test>, ...)`**: all of them hold.
- **`elapsed(<time>)`**: the game has run this long.

### `guards().when(<test>, <action>)...[.else(<action>)]`

Does the first action whose test holds. `match(<field>).when(<value>, <action>)` compares with values.

```ts
player.on("gamble", guards()
  .when(player.state.local.gold.atLeast(100), player.state.local.gold.set(0))
  .else(player.state.local.gold.add(5)));
```

## Devices near each other

Devices notice each other by radio, and read each other's `neighborhood` state (with a full root, only numbers and ids).

```ts
export const charger = deviceClass({ name: "charger", state: { neighborhood: { open: number({ min: 0, max: 1 }, 1) } } });

player.every(seconds(1), player.state.neighborhood.power.add(1)).precondition(charger.near);
player.onEnter(charger.touch, player.state.local.gold.add(1));
```

### `<class>.touch`, `<class>.near`, `<class>.far`

The nearest device of that class, at most this far. Far is anything in reach. As a condition: there is one. A rule can name only one such device, and none if it has inputs or `random`.

- **`.state.<field>`**, **`.id`**: what it shows, and its id.
- **`.where(<test>)`**: only those that pass: `charger.near.where(charger.state.neighborhood.open.atLeast(1))`. Compares with plain numbers only.
- **`.count()`**, **`.sum(<field>)`**, **`.max(<field>)`**: over all of them. To test or to use as an amount.
- **`absent(<reach>)`**: there is none.
- **`.heardWithin(<time>)`** on a value: it is this fresh.

NOTE: `onLeave` knows only the `id` of the one that left.

NOTE: of two classes, only one may have `onEnter`, `onLeave` or `every` that names the other. An `every` that names a [card](cards.md) does not count.

### Distance

A class advertises only if another reads it, and only the fields read by radio go on the beacon ([only what a game uses](architecture.md#only-what-a-game-uses)).

Distance is judged by the strength of the radio, so a body or a wall makes a device seem farther. Try it where you play.

```
neighborhood: {
  advertiseEvery: seconds(5),
  leaveAfter: seconds(20),
  distance: { rg_box: { touch: -45, near: -65 } },
  pairs: [{ listener: player, neighbor: charger, advertiseEvery: seconds(2), leaveAfter: seconds(8) }],
}
```

A device says where it is every `advertiseEvery`, and is gone when silent for `leaveAfter`. `distance` gives signal strengths in dBm for a device type; -50 and -70 if not given. `pairs` changes the times for two classes.

### Transactions

A trade between two devices: both change or neither.

```ts
export const shop = deviceClass({
  name: "shop",
  state: { local: { gold: number({ min: 0, max: 9999 }, 0), stock: number({ min: 0, max: 50 }, 10) } },
});

player.on("buy", transaction({ onPart: "assumeFailed" })
  .request(player.state.local.gold.atLeast(10), [player.state.local.gold.subtract(10), player.state.local.potions.add(1)])
  .response([shop.state.local.gold.add(10), shop.state.local.stock.subtract(1)]))
  .precondition(shop.near);
```

- **`onPart`**: what a side does that cannot tell how the trade ended, when the two part in the middle: `"assumeFailed"`, it behaves exactly as if the trade failed and makes none of what it held back; `"assumeSucceeded"`, exactly as if it succeeded and makes all of it, numbers and other writes alike. The other side may have ended the other way, and neither mode promises more: under `"assumeFailed"` a shop that never hears whether the buyer settled keeps its goods and takes none of the gold, which the buyer paid for goods it has: the gold vanishes and the goods exist twice; under `"assumeSucceeded"` a buyer that never heard the shop's answer pays and takes the goods, which the shop never gave.
- **`giveUpAfter`**: how long to wait for an answer; 20 seconds.
- **`offer`**, **`answer`**: the trade's two [messages](#messages).
- **`.request([<test>], <action>)`**, **`.response([<test>], <action>)`**: this device's half, and the neighbor's.

A transfer is a write in each half: the request subtracts, the response adds the same amount, or the other way round. An amount one side computes and the other needs goes in a [message](#messages): to move as much as fits, the responder answers with the least of what there is and the room, and gives that; the request takes the answer's number ([a card's example](cards.md)).

A change past a field's limit refuses the trade. The request's changes are held back until the trade settles, so they are amounts of numbers (`add`, `subtract`, `set` of a number). A response that writes anything is held back too, until the other side confirms, and may write anything: numbers, a device id, `raise` a Flag, append to a list or a log, start or cancel a timer. A response that writes nothing ends when it accepts. Holding and what a reboot does to a held response: [architecture](architecture.md).

A held response's numbers are reserved: the units it gives stay in their field, unshown, and no other rule may spend them; the room for what it adds, no rule may fill. Its other writes are held back unshown and made when the part settles, or in doubt as `onPart` assumes, on the state as it then is, so a write the device made meanwhile comes first and the settle's lands last; a timer whose time passed while it was held fires right after. Several held parts may write one field at once, sets too: settled, each makes its writes in turn, so the later settle's set wins. They take at most 48 bytes of a response's writes that are not amounts, a device id 8, a timer 6, a Flag 3, a list's element 2 and its bytes; the build refuses more.

A test may not rely on what is held back: it holds only if it holds whether the held parts settle or not. A test of a field that held parts write other than by amounts is tried on the state as it is and with each combination of those parts settled, and passes only if it passes on all of them; a branch whose test holds on some and not on others refuses the event. This holds for other trades' responses and the device's own rules alike. So two buyers asking at once for a shop's one key, a Flag its response tests and raises, do not both get it: while the first buyer's part is held, the second's response test fails on the outcome where the first settles. A number's test reads it as it is: its reservation keeps the units it bounds from being spent twice. A device has at most 4 open transactions, so a test is tried at most 16 times. A response's answer is made the same way: made on each outcome, it must be the same on all of them, or the offer is refused, so an `event.flag` of a field a held part writes answers only once that part has settled.

Two devices of one class trade too: the one whose rule starts it runs `request`, the other `response`. Each half names its own device's fields, so `player.state.local.gold` in `response` is the other's gold.

```ts
player.onEnter(player.near, transaction({ onPart: "assumeFailed" })
  .request(player.state.local.gold.atLeast(5), player.state.local.gold.subtract(5))
  .response(player.state.local.gold.add(5)));
```

#### Messages

A half reads the other side only through the other side's message. The initiator sends the **offer** with its request; the responder sends the **answer** with its accept. Each has at most 4 entries, by name:

- a field of the sender, `local` or `neighborhood`, passed on: its value when the message is made, less what the sender's other open trades reserve;
- `event.u32(<min>, <max>, <value>)`: a number made from the sender's fields, params or, for the answer, the offer;
- `event.flag(<test>)`: 1 when the test holds, else 0.

```ts
export const shop = deviceClass({
  name: "shop",
  state: { local: { gold: number({ min: 0, max: 9999 }, 0), stock: number({ min: 0, max: 50 }, 10),
    price: number({ min: 1, max: 20 }, 10) } },
});

const buy = transaction({ onPart: "assumeFailed",
  offer: { level: player.state.local.level },
  answer: { price: shop.state.local.price, inStock: event.flag(shop.state.local.stock.atLeast(1)) } });
player.on("buy", buy
  .request(buy.answer.inStock.atLeast(1), [player.state.local.gold.subtract(buy.answer.price), player.state.local.potions.add(1)])
  .response(buy.offer.level.atLeast(2), [shop.state.local.gold.add(shop.state.local.price), shop.state.local.stock.subtract(1)]))
  .precondition(shop.near);
```

The response reads `buy.offer`, the request `buy.answer`, in tests and as amounts; neither reads the other's fields. Between a guest and its host, which read each other in a visit, a response also reads the guest's fields.

A request tests its condition twice: before the offer, on what the neighbor advertises, the tests of the answer left out; and when the accept comes, with the answer. Amounts it takes from the answer are taken then, in the step that settles: at the offer it reserves only the least of them. If the test fails or it cannot pay, the trade is declined.

#### A failed trade

A trade that fails changes nothing:

- **refused**: the response's test failed, or a change passed a field's limit;
- **declined**: the request failed on the answer;
- **no answer**: the neighbor did not answer in time. `onPart` says what each side keeps.

Neither side records a refused or declined trade. The device that started it renders with the event `"tradeFailed"`, the event that started the trade and why ([screens](screens.md#renderevent-api-ctx-dt)). Count failures there, in the render's [context](screens.md#the-context).

NOTE: a trade that is still open with a neighbor cannot be started again. A fifth open trade that a device starts gives up its oldest. A device that answers with all four taken leaves the offer unanswered, and the other sends it again. The end of a trade stays on the device; with a partial root, trading needs no root.

## The game

### `defineGame({ params, state })`

What the whole game has. `export const game = defineGame({ ... })`, at most one. The game is the class the root plays.

- **`params`**: [params](#params) that all classes read.
- **`state`**: `global`, the [values of the game](state.md#values-of-the-game), and `local`, which only the root sees and changes.

The root runs the rules of the game, as a device runs those of its class: `on` with inputs and timers, and `every`. They have no merge. The root never moves: it is nobody's neighbor, and the game has no `neighborhood` state, no `onEnter` or `onLeave`, and no transactions. It sends timeline events, and does not react to them. Its [device adapters](screens.md) are those of `game`: the buttons and the screen of the root's device.

A game needs no other class. `definePackage({ classes: [] })` with a game is a game the root plays alone.

### `game.timelineEvent("name", { ... })`

A message to all devices. Each gets it, also one that was away. The root sends it in a rule with `.send({ ... })`; a class reacts with `on`.

```ts
export const alarm = game.timelineEvent("alarm", { team: event.u32(0, 1) });
game.on("red", alarm.send({ team: 0 }));
player.on(alarm, player.state.neighborhood.power.set(100)).precondition(player.params.team.is(alarm.data.team));
```

`{ once: true }` as a third argument: the build proves that it is sent at most once.

`{ late }` as a third argument: what a device that hears it late does, `"now"` (the default), `"atItsTimeIfAlone"` or `"atItsTime"` ([late entries](sessions.md#late-entries)). A storm that stops a tick may so stop it from when it began, also on a device that was out of reach then:

```ts
export const storm = game.timelineEvent("storm", { on: event.u32(0, 1) }, { late: "atItsTime" });
farm.on(storm, farm.state.local.stormy.set(storm.data.on));
farm.every(1000, farm.state.local.grain.add(1)).precondition(farm.state.local.stormy.atMost(0));
```

NOTE: a session has room for some hundred of them. Use them for what matters: a winner, a new round.

#### Lasting events

`{ lasts }` as a third argument: the event lasts that long, in game time, from when it comes, and ends by itself on every device by its own clock, also on one that hears nothing more ([lasting events](sessions.md#lasting-events)). A disaster that strikes a district for 30 s unless the organizer gives it another length:

```ts
export const disaster = game.timelineEvent("disaster", { district: event.u32(0, 1) }, { lasts: seconds(30) });
game.on("north", disaster.send({ district: 0, length: game.params.disasterLength }))
  .precondition(disaster.inactive({ district: 0 }));
station.on(disaster.start, station.state.local.struck.set(1)).precondition(station.params.district.is(disaster.data.district));
station.on(disaster.end, station.state.local.struck.set(0)).precondition(station.params.district.is(disaster.data.district));
station.every(1000, station.state.local.supplies.add(1)).precondition(station.state.local.struck.atMost(0));
```

- **`lasts`**: whole seconds, at least one (`seconds(30)`, `minutes(2)`). It is the default of the event's `length`, a field every lasting event has besides its own: seconds, up to 65,535, that `send` may give (`length: game.params.disasterLength`) and a reaction reads (`disaster.data.length`). Its data, `length` among it, takes at most 16 bytes.
- **`disaster.start`** and **`disaster.end`**: what a class reacts to, with `on`, each once on every device for each event: the start when the event comes, the end when it ends by the device's clock, early or late as the organizer changed it. A reaction to the end reads the event's data. `on(disaster, ...)` of a lasting event is refused: say `disaster.start`.
- **`disaster.active(where?)`** and **`disaster.inactive(where?)`**: a test of whether one is underway by this device's clock, of those whose data has the values `where` gives (`{ district: 0 }`). Two sent together both last, each ending by itself: `active` holds while either does, and each has its end. A rule of the root reads them by the root's timeline. Not in a guest, a request's or a transaction's rule: what they read is the device's own (`GAME1036`).
- **Ending it sooner, or later**: the organizer's `end <n>` on the root's [console](console.md#end-n) or the admin page ([sessions](sessions.md#lasting-events)). No rule of the game changes an end.
- **The adapter** reads one: `game.lasting.disaster.active({ district: 0 })` ([screens](screens.md#renderevent-api-ctx-dt)).

### Schedule

What the root does by itself, and when: `definePackage({ schedule: [...] })`. A 15-minute round, a 5-minute break, a siren a minute into the second round, and the end an hour after the first start:

```ts
export default definePackage({
  classes: [player],
  schedule: [
    { do: "pause", at: gameTime(900) },
    { do: "start", at: after(300) },
    { send: siren.send({ team: 0 }), at: after(60) },
    { do: "pause", at: sinceStart(3600), prepared: true },
  ],
});
```

- **`do`**: `"start"`, `"pause"`, `"provision"` (provisioning begins, from a pause), `"endProvision"`.
- **`send`**: a [timeline event](#gametimelineeventname---), which reaches the classes as one a rule of the game sends. One with `{ once: true }` cannot be in the schedule: the build proves "once" of rules only.
- **`at`**, when the step comes:
  - `gameTime(s)`: at that game time, which stands still while the game is paused.
  - `after(s)`: that long after the previous step. The first step counts from the first start. Starts and pauses of the organizer between do not move it.
  - `sinceStart(s)`: that long after the first start.

  The time is whole seconds: a number, or a setup param of the game (`game.params.round`), which the [setup](setups.md) gives, read as seconds. A runtime param cannot be. Not `seconds(…)` or `minutes(…)`: those give ms, for timers, and the build refuses them here. A setup value that is a time of the schedule cannot also be a timer's delay, which is ms: the build refuses it at the timer (`GAME1023`).
- **`prepared: true`**, a start, a pause, or a `send`: the root sends it to all devices as soon as it knows when it comes, and each takes it by its own clock, also one that is out of reach of the root then, and ends a [lasting one](#lasting-events) so too. A prepared event's data takes at most 16 bytes, as each device holds it until then. Without it, the root does the step when it comes, and a device hears of it as of the organizer's.

Steps come in order: each waits for the one before. A step by game time is not known while the game is paused, so a pause of the organizer moves it on: the root takes back a prepared one and sends it again once the game runs. The organizer can still pause and start at any time, do the next prepared step now, and skip a step ([console](console.md#running-a-game)). The session must still be started, by the organizer or by a start scheduled from now. How it works, and what it costs the timeline: [sessions](sessions.md#the-games-schedule).

### `game.request("name", { ... })`

A question to the root, with either kind of root. A device sends it with `.send({ ... })`; the root's `on` decides, as requests arrive. There is no answer: the root can send a timeline event.

Under a partial root a device keeps its requests until the root acknowledges them, at most 64 (`Outbox::capacity`). With 64 unacknowledged, as when the root is long out of reach, an event that would send one more is refused, without a word, until the root acknowledges some: its button does nothing (`LocalPlay::room`). A device makes at most 4,294,967,295 requests in a session; then it stops with `Requests`, or under a full root the root does ([limits](errors.md#limits)).

```
const claim = game.request("claim", { team: event.u32(0, 1) });
player.on("claim", claim.send({ team: player.params.team }));
game.on(claim, won.send({ team: claim.data.team })).precondition(...);
```

### Invariants

What must always be true, with a full root. A broken one warns the organizer and changes nothing.

```ts
player.invariant("no rich potions", state => state.gold < 400 || state.potions === 0);
const fair = invariant("gold", total(player.state.local.gold, shop.state.local.gold).atMost(5000));
```

Game-wide ones go in `definePackage({ invariants: [fair] })`: `total`, `highest`, `lowest`, `count`, `exactlyOne`, `conserved`, or a function of the game. The root checks them over each device it keeps a copy of ([full root](full-root.md#invariants)):

- **`total(f, ...)`**: the sum of the fields over those devices. **`highest(f)`**, **`lowest(f)`**: of one field, 0 with no device. **`count(cls)`**: how many devices of the class. Each `.atMost`, `.atLeast` or `.equals` a number or another of them.
- **`exactlyOne(f)`**: exactly one device of the field's class holds a value other than 0 (of a device id: one that is set).
- **`conserved(f, ...)`**: the sum of the fields over the devices equals the same sum over those devices' starting states, as the setup gave them; a device that joins adds its start to both. The fields may be of several classes: `conserved(player.state.local.gold, shop.state.local.gold)` lets gold move between players and shops, and come from nowhere else.

The build checks them against the rules (`GAME1035`, `invariant-checks.ts`). Invariants are advisory: what breaks one is a warning, since the root reports it while the game plays, and a game may break one on purpose, quieted with a [`tet-ignore`](errors.md#ignoring-a-warning). Only a declaration that can never hold is an error:

- **A comparison that never holds**, whatever the devices hold, as `total(...).atMost(-5)`: an error, as the declaration itself is wrong.
- **`exactlyOne` at the start.** A field that starts at 0 on every device is held by none. For each setup, the devices of the class that start with a value other than 0 must be able to number one: two named devices that both start with it, or none, breaks it.
- **A rule of one device** that may change the sum of its own conserved fields, or whether it holds an `exactlyOne` field, is reported at the rule. Moving units between two conserved fields of one device keeps the sum, if neither stops at a limit: a change in a rule stops at its field's limits, and what does not fit is lost, so test that there is room.
- **A transaction**, with both halves settled: the request's changes and the response's must add up to nothing (with `exactlyOne`, the two devices hold the field as many times after as before), whatever its messages carry. A message entry stops at its min and max: `answer: { price: event.u32(0, 5, shop.state.local.price) }` with a price up to 20 takes at most 5 from the buyer, and the shop gets the whole price. Reported at the transaction. Both halves are read on the state before the trade: what the request takes from its own fields, it takes as they were when it made its offer.
- **What the build cannot see into** is told as "may break" instead of "breaks": a [JavaScript](screens.md#javascript-in-rules) action that names the field's part of the state, a container, `div`, `mod`, `times` of two fields. The build reads the tests of fields, inputs and messages, and leaves out the others (of time, of values of the game, in JavaScript), so a rule that only such a test keeps from breaking an invariant is reported too. With `--proof-limit 0` ([compiler](compiler.md#the-command)), rules and transactions are not checked.

What the build does not check, and breaks `conserved` and `exactlyOne` by design: a transaction whose two sides [part in doubt](#transactions), which `onPart` resolves on each side alone, so that units vanish or exist twice; a [correction](full-root.md#corrections), which changes a device's values but not its start. The root's warning is how the organizer hears of them.

## See

- [State](state.md): kinds of state and who decides.
- [Screens](screens.md): buttons, screens, JavaScript.
- [Errors](errors.md): what the build says; the limits.
- The example games in `ts/games/`.
