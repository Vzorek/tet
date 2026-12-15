# Screens, buttons and JavaScript

A *device adapter* joins a class to a type of device: it turns buttons into events, and state into what the device shows and plays. One file for each class and device type:

```
adapters: {
  player: { rg_box: "./player-rg_box.ts", generic: "./player-generic.ts" },
}
```

`generic` is for Studio's simulator. A class plays only on the device types it has a file for (the root needs none); one file may serve several. The adapters of `game` are the root device's: its buttons make the game's events, and its screen shows the game's state.

```
import { defineAdapter } from "./authoring.js";
import type { player } from "./game.js";

defineAdapter<typeof player>(game => ({
  on: { tap: () => game.events.jump() },
  render: (event, api) => api.text(game.paused.get() ? "Paused" : "Power: " + game.state.local.power.get()),
}));
```

A tap makes the player's event `jump`. The game then decides whether it may happen.

## Buttons

`on` has a function for each button, by its name. It returns an event of the game, or nothing. It gets the device's clock in ms, then the event's [parameters](#parameters), for a [card](cards.md) its host's id instead, and last the render's [context](#the-context), which a button may change: a cursor it moves.

- **`rg_box`**: `primary`, `secondary` and `back`, its buttons on the screen; `tick`, once a second.
- **`semaphore`**: for each of its buttons SW1 and SW2, `sw1_` or `sw2_` and `pressed`, `released`, `clicked`, `double_clicked`, `hold_started` or `hold_ended`; `chord`, a click of both at once, with the parameter `buttons`, always 3 ([how it tells them](devices.md#the-semaphores-buttons)); and `tap` and `light`, only from the [console](console.md).
- **`s3-root`**: `tap` and `light`, only from the [console](console.md).
- **`logic-v2.0`**, **`logic-v2.1`**: for each button, `left_up` to `left_enter` and `right_up` to `right_enter`, `<button>_pressed`, `_released`, `_clicked`, `_double_clicked`, `_hold_started` and `_hold_ended`; and `left_chord` and `right_chord`, a chord of one cross, with the parameter `buttons` ([devices](devices.md#logic-v20-and-logic-v21)).
- **`robodeck`**: `boot`, a press of BOOT; for each button of its D-pad, `up` to `right`, `<button>_pressed`, `_released`, `_clicked`, `_double_clicked`, `_hold_started` and `_hold_ended`; and `chord`, a chord of the D-pad, with the parameter `buttons` ([devices](devices.md#robodeck)).
- **`generic`**: any name. Each becomes a button in the simulator.

### Parameters

Some events carry numbers, such as which buttons a chord pressed. The handler gets them as an object after the clock, `{}` for an event without any. To keep one, pass it on to an event of the game whose [input](rules.md#classonevent-action) takes it:

```
const chord = player.input("chord", { buttons: event.u32(0, 31) });   // game.ts
```

```
on: { left_chord: (now, { buttons }) => game.events.chord(buttons) },
```

The game records the input, as any other, and nothing else of the event: a parameter that no handler passes on costs nothing. A value out of the input's range refuses the event.

The build refuses a name the event lacks. With the device type, or a family, after the class, the editor knows each event and its parameters too: `defineAdapter<typeof player, "logic">(...)`. They are declared in `ts/analysis/device-types.ts`, each `u8`, `u16` or `u32`, and `npm run declare:devices` writes them into `DeviceEvents` in `ts/games/authoring.d.ts`.

### `game.events.<event>([<value>, ...])`

Values in the order of their names in the alphabet: with `{ team, amount }`, first the amount.

## Screens

### `render(event, api, ctx, dt)`

Sets what the device shows and plays, by calling `api`, its device type's methods. Each call sets a part, and what a render does not set stays as it was: a render sends only what changed. It returns in how many ms it wants to run again, or nothing to wait for the next event.

```
render: (event, api) => {
  api.leds.fill(game.state.local.power.get() > 50 ? 0x00ff00 : 0xff0000);
}
```

`event` says why it runs, by its `kind`:

- **`"changed"`**: what it reads changed: the game loaded, paused or went on, provisioning began or ended, a guest came or went, the class's state changed, a button was pressed, or something the last render read besides the state reads otherwise now: a value of the game, a neighbor's advertised value or an aggregate over the neighbors, a neighbor coming into or leaving reach. The runtime keeps the reads of the last render and asks them again each tick (`partial::RenderReads`), so a screen that shows only what it hears, as a boss's hit points, follows it.
- **`"frame"`**: the frame it asked for came due.
- **`"tradeFailed"`**: a [trade](rules.md#a-failed-trade) this device started failed and changed nothing. `event.trade` is the event that started it, `event.failure` why: `"refused"`, `"declined"` or `"noAnswer"`. Of several failures between two renders it hears the last.
- **`"guestDone"`**: a visit to this host finished, and the [card](cards.md) may go. `event.guest` is the card.

`dt` is the ms since the last render. A delay under 20 ms, 0 among them, is 20, a pass of a board's loop.

A render runs on a copy of the state that is thrown away: what it does is never sent, journaled or replayed, and the rules never see it.

It may read:

- **`game.state`**: the device's state, in the groups and with the names of the rules, typed as the game declares it ([below](#the-devices-state)).
- **`game.params.<name>.get()`**: its params, and the game's: a class's adapter has those too, though its types name
  only the class's. A `setup.key` param of a [list the setup gives](state.md#entries) also has `name()`, its name in the setup's list.
- **`game.time.get()`**: how long the game has run, in ms.
- **`game.left.get()`**: how much game time is left, in ms like `game.time`, until a scheduled pause stops the game, by this device's clock: one the organizer [scheduled](sessions.md#scheduled-starts-and-pauses), or a prepared one of the [schedule](rules.md#schedule); `undefined` while none is scheduled. For a countdown.
- **`game.scheduled("<timer>").get()`**: when a timer ends, in game time; `undefined` while it is not running.
- **`game.lasting.<event>.active(where?)`**: whether a [lasting timeline event](rules.md#lasting-events) is underway by this device's clock, of those whose data has the values `where` gives: `game.lasting.disaster.active({ district: 0 })`. On the root, by its timeline. The rules' `disaster.active(...)` reads the same; a guest's adapter has none. A start or end renders again, also where no state changes with it (`PartialSession::heard_changed`).
- **`game.paused.get()`**: whether the game takes no input: loaded but not started, or paused. How a paused game looks is the adapter's.
- **`game.provisioning.get()`**: whether the organizer [prepares](sessions.md#provisioning) the game: for example, how to prepare a card.
- **`game.guest.get()`**: the [card](cards.md) on a host's reader, `{ type, id, refused }`: its id once a visit read it, why the visit refused it if it did; `undefined` while none is there.

### The device's state

`game.state` is what the device has, as the rules name it: `game.state.local.power.get()` for `player.state.local.power`.

- **`local`**, **`neighborhood`**, **`global`**: the class's own state, each group as the class declares it; the root's adapter, the game's, has the game's `local`. A number reads as a number, a `Flag` of its own as true or false, a `Sum` of its own as the device knows it. A list has `size()`, `at(<index>)`, `last()`, `has(<value>)`.
- **The [values of the game](state.md#values-of-the-game)**, in `global` beside the class's own, once the adapter names the game after the class: `defineAdapter<[typeof station, typeof game]>`. A number each, a `Flag` a boolean, true once raised, as the class's own. The game's own adapter has them by its type; a guest's has none.
- **[Entries](state.md#entries)**: as in the rules, `teams.get(<key>).points.get()`, the key an entry's place from 0 or its name; with fixed names also `teams.red`. `teams.entries()` lists every entry in order, `{ name, index, value }`: its name the setup's for a list the setup gives, its index for an `indexed` value. A key past the entries, or a name the list lacks, stops the game with `Logic`. The build's render check has no setup: it renders with stand-in names, as many as the list can have, so that it measures the most entries, and first those the code reads entries by, `teams.get("Rebels")`, so that a read by name renders there as on a device (`checkNames`).

```
defineAdapter<typeof game>(game => ({
  on: {},
  render: (event, api) => {
    let board = "";
    for (const team of game.state.global.teams.entries()) board += ` ${team.name}:${team.value.points.get()}`;
    api.text("teams" + board);    // teams Rebels:2 Smugglers:1
  },
}));
```

The build lists, for each adapter, only the values, entries, params, events and timers whose names its code writes out (`readTables` in `ts/analysis/adapter-core.ts`), and the device makes nothing for the rest: a game pays only for what its adapters read. So the build refuses a name computed at run time, `state.local["stock" + i]`, unless each name it can be is a string the code writes out, as a key of `["n", "done"] as const`: write the names out. An entry's key is a value, not a name: `teams.get(team)` with a computed `team` reads, as the device keeps every name of a list it reads. The console's `state` shows the whole state, read or not: its names ride in the adapter's last line, a comment the engine drops (`stateLine`), and the device keeps them outside the engine, for the console only. The adapter keeps a copy of the setup's names only of a list whose entries or `setup.key` param it reads, from the setup the device holds: at most 32 names of at most 32 bytes, at most 16 for the entries of a value (`JsGame::setup_names`).

The device's state is one object, typed and grouped as the game declares it, so that the rules and the screens read it alike: before, the class's own state was flat, and the game's values an untyped map by name, whose entries were strings such as `"teams.0.points"`, without the setup's names. A class's adapter names the game for its values, as a class's type does not know its game.

### The context

`ctx` is the render's own values between frames: when a flash ends, a blink's phase, a menu's cursor. The adapter declares what it starts as, with numbers, booleans and strings of at most 32 bytes, at most 32 keys:

```
context: { failed: 0, flashLeft: 0 },
```

Each run starts from a copy: a restart, or a new run, starts it afresh; a pause keeps it. It lives on this device only, and the game never sees it. The build refuses a key the context lacks, and a value of another kind.

A beep or a blink is a part of the picture that changes on its own, and the API has no such call: a render keeps the time it ends in `ctx`, counts it down by `dt`, and asks for a frame when it is due. A failed trade that flashes the LEDs red for 2 s, blinking at 4 Hz:

```
context: { flashLeft: 0 },
render: (event, api, ctx, dt) => {
  if (event.kind === "tradeFailed") ctx.flashLeft = 2000;
  else ctx.flashLeft = Math.max(0, ctx.flashLeft - dt);

  const lit = ctx.flashLeft > 0 && Math.floor(ctx.flashLeft / 125) % 2 === 1;
  api.leds.fill(lit ? 0xff0000 : 0x000000);
  return ctx.flashLeft > 0 ? 125 : undefined;
}
```

A tone is the same with a Logic board's `buzzer.setTone`, and `setTone(0)` when it ends.

### What a device can do

Each device type has its own `api`; name the type after the class, `defineAdapter<typeof player, "semaphore">`, and the editor and the build know its methods. Every type has `text(text)`: on the RG box the screen's body, on the others a line on the console (`TET OUTPUT`), and what Studio's simulator and `tet test` show as the device's `shown`. A colour is a number, `0xrrggbb`.

A call out of range does nothing on the board: a place off it, such as LED 12 or 2.5, a colour past `0xffffff`, a button or a sound it lacks, or a RoboDeck rectangle with nothing left once the panel cuts it to its edges. The build refuses what it can tell: a literal place off the board (`api.leds.set(12, …)`, `adapter-core.ts`'s `boardCoordinates`), and an unknown button or sound, which the types (`RgBoxButton`, `BoardSound`) do not take. One the render computes, Studio's simulator and `tet test` report as a warning, each once: the simulator's board ignores the call as a real one does (`RecordingHardware`'s `_render_warnings`), and its frame lists it as the device's `renderWarnings`; Studio shows it under the runtime problems, and `tet test` as `warnings`, which do not fail the test. A board's console does not report them: nobody playing or organising reads it.

On a board, the root's glow, a hard error and the organizer's blink go over what the game set; the game's picture comes back after them.

### The RG box

```
render: (event, api) => {
  api.screen.title("Pump");
  api.screen.body("Water: " + game.state.local.water.get());
  api.screen.button("primary", "Pump", !game.paused.get());
  api.screen.button("back", "Stop");
}
```

- **`screen.title(text)`**, **`screen.body(text)`**: at most 80 and 2048 bytes; longer is cut. A long body can be scrolled.
- **`screen.button(slot, label, enabled)`**: `primary`, `secondary` and `back`, from left to right. An empty label hides it. A label has at most 24 bytes; it is enabled unless `enabled` is false.
- **`screen.popup(title, body)`**, **`screen.popupButton(slot, label, enabled)`**, **`screen.closePopup()`**: a panel over the others, whose buttons take the place of the main panel's until it is closed.
- **`screen.status(label, countdownSeconds)`**: the bar on top: a label of at most 12 bytes in place of the device's name, a countdown in place of the clock.
- **`screen.clear()`**: no title, body, buttons or popup.
- **`playSound(name)`**: one of the box's own sounds, once: `accept`, `beep`, `drop`, `error`, `points`.

A card laid on the reader is always one visit ([cards](cards.md)), whatever the screen shows: the card enters, and the classes' `onEnter` decide what it does. The box draws what a render set once per pass of its loop.

### The Logic boards

A `logic-v2.0` and a `logic-v2.1` have the same buttons, two LED strips and a buzzer, on other pins. They show the same, so one file serves both: name it for the family `logic`, which stands for both device types.

```
adapters: { player: { logic: "./player-logic.ts", generic: "./player-generic.ts" } }
```

The build makes the adapter once for each type, `adapter-player-logic-v2.0.js` and `adapter-player-logic-v2.1.js`; the package holds both. Naming one type, such as `"logic-v2.0"`, serves that board only; naming it beside `logic` is a duplicate, and refused. A family is a name of the build's (`ts/analysis/device-types.ts`), not a device type: no board says it is a `logic`.

```
render: (event, api) => {
  for (let x = 0; x < 10; x++) api.display.set(x, 9, x < game.state.local.power.get() / 10 ? 0x00ff00 : 0);  // a bar
  api.status.set(0, game.paused.get() ? 0x0000ff : 0);
}
```

- **`display.set(x, y, colour)`**, **`display.fill(colour)`**: the 10×10, column `x` from the left and row `y` from the top, 0 to 9.
- **`status.set(i, colour)`**, **`status.fill(colour)`**: the 5 LEDs on top, `i` from the left, 0 to 4.
- **`buzzer.setTone(hz, volume)`**: a tone of 50 to 10000 Hz until the next, 0 for none; `volume` 0 to 100, 100 when left out.
- **`playSound(name)`**: the RG box's sounds, once, over the tone, which comes back after it.

The board plays each sound as a few short tones from 3 to 4.8 kHz, around the 4 kHz resonance of the v2.1 board's piezo (`cue_tones` in `devices/logic/screen.hpp`); tones far from it are quieter. How loud they are on a v2.0 board is not known (see [Devices](devices.md#logic-v20-and-logic-v21)). A new sound cuts off the one playing. The board has its own two: three short chirps at 4 kHz when the organizer looks for it, and one long 2.8 kHz tone, below every sound, when a hard error stops the game, which silences the game's tone while it lasts. A sound lasts at most 0.4 s.

### The RoboDeck

A `robodeck` has a 64×64 LED panel.

```
render: (event, api) => {
  api.panel.fill(0);
  api.panel.rect(0, 60, game.state.local.power.get() * 64 / 100, 4, 0x00ff00);  // a bar that grows
}
```

- **`panel.set(x, y, colour)`**: a pixel, column `x` from the left and row `y` from the top, 0 to 63.
- **`panel.rect(x, y, w, h, colour)`**: `w` × `h` pixels from `x`, `y`. What is off the panel is left out.
- **`panel.fill(colour)`**: the whole panel.

The panel has at most 16 colours at once, black among them. A colour no pixel shows any longer makes room for a new one; while all 16 are in use, a further colour is drawn as the nearest of them.

### The semaphore

A `semaphore` has 12 LEDs.

```
render: (event, api) => api.leds.fill(0x00ff00),
```

- **`leds.set(i, colour)`**: LED `i`, 0 to 11.
- **`leds.fill(colour)`**: all 12.

The board dims them to an eighth. `devices/semaphore/screen.js` draws a bar, `charge(api.leds, value, max, colour)`: `round(value × 12 / max)` LEDs are lit, so 0 lights none, `max` all 12, and half of `max` six, for any `max` of at least 1; the rest are dark. It is the one drawing it has, because it is what GhostBuster's original firmware drew on the same 12 LEDs. A game folder that `tet test` or `tet studio` opens holds all its code, so copy it in as a `.ts` file, as `ghostbuster` does with `semaphore-screen.ts`; `ts/test/semaphore-screen.test.ts` runs its tests on the original and on each copy.

### Why an API

A render used to return the whole picture as text, which `Node` compared with the last and the board decoded. A beep or a flash is no picture, so a game faked it with a time in a variable of the file, and a render ran only on a change or once a second, so a blink had no frame to draw on. Calls set what changed, a render asks for the frames it needs, and the board keeps the picture: a frame costs no string, which matters on the RG box's heap and flash. The API sets a state, never a happening, such as a beep or a blink, so that each part of a board has one owner; `playSound` is the one exception, a sound the board has of its own. A game's helpers for beeps or blinks are not provided: a game writes them with `ctx`, `dt` and the delay it returns, as above.

`Node` decides when to render from what the render reads, its state, the pause, provisioning and the guest, never from what it set: the calls are deltas, and the board has the picture.

## Readings

What a button or sensor says at the moment, such as "held down". Declare it in the class:

```ts
export const pack = deviceClass({
  name: "pack",
  physical: { trigger: physical.Flag() },
  state: { local: { power: number({ min: 0, max: 100 }, 100), parts: number({ min: 0, max: 20 }, 0) } },
});

pack.every(seconds(1), pack.state.local.power.subtract(1)).precondition(pack.physical.trigger.atLeast(1));
```

Then fill it in the device adapter:

```
definePoll<typeof pack>((now, hardware) => ({ trigger: hardware.read("button") > 0 }));
```

`definePoll` stands beside `defineAdapter`. It sees the device only, not the game.

- **`rg_box`**: `card` is 1 while a card lies on the reader, `audio` while it plays.
- **`semaphore`**: `sw1` and `sw2`, 0 released, 1 pressed, 2 held past half a second; `battery`, set from the console.
- **`s3-root`**: `button` and `battery`, set from the console.
- **`logic-v2.0`**, **`logic-v2.1`**: each button by its name, `left_up` to `right_enter`: 0 released, 1 pressed, 2 held past half a second. A button held since the board started reads 0 until it is let go and pressed again.
- **`robodeck`**: `boot`, 1 while it is held; each D-pad button by its name, `up` to `right`: 0 released, 1 pressed, 2 held past half a second. A button held since the deck started reads 0 until it is let go and pressed again.
- **`generic`**: any name. Each becomes a button in the simulator, 1 while held.

In the simulator, in Studio and `tet test`, a reading nobody has set yet reads 0, as a board's button reads at rest, so a poll can read a button that was never pressed (`RecordingHardware::reading`). On a board, a name the board does not have stops the poll with an error. So the build refuses a name its device type does not have, in a TypeScript device adapter of one of these types or of a family whose boards have the same readings (`GAME1004`, by the lists in `ts/analysis/device-types.ts`, which `ts/test/device-readings.test.ts` checks against the firmware); a name the poll computes, a JavaScript adapter and `generic` are not checked.

## JavaScript in rules

Where actions are not enough, `run()` takes a function of your own.

```ts
pack.on("craft", run(({ local }) => {
  const made = Math.min(local.parts, Math.floor(local.power / 10));
  local.parts -= made;
  local.power = Math.min(100, local.power + made);
})).precondition(run(({ local }) => local.parts > 2));
```

It names the parts it needs:

- **`local`**, **`neighborhood`**, **`global`**: the class's state. Change it by writing to it.
- **`params`**: to read.
- **`inputs`**: the event's input, or a timeline event's or request's data.
- **`neighbor`**: `neighbor.id` and `neighbor.state`, of the device that the rule's conditions name.
- **`physical`**: readings, a `Flag` as 0 or 1.
- **`api`**: the rest, below.

`run()` goes wherever a rule takes an action or a test, but not inside an array of actions.

### `api`

- **`api.send.<message>({ ... })`**: a request, or on the root a timeline event.
- **`api.timers.<timer>.start(<ms>)`**, **`.cancel()`**
- **`api.add.<value>(<n>)`**, **`subtract`**, **`max`**, **`min`**, **`set`**, **`raise`**: change a [value of the game](state.md#values-of-the-game). Not of an [entry](state.md#entries).
- **`api.read.<value>()`**: a value of the game, on the root, with a partial root.
- **`api.time`**, **`api.self`**: the game's time in ms, the device's id. A request and a transaction have no time.

### What it may do

Every device must come to the same result, and a small device must be able to run it. So:

- It keeps nothing between calls, and has no `Date`, `Math.random` or `fetch`. For chance, take a `random.u32` as an input. It uses `Math` only as `Math.<name>`: given to a variable or a function, it could reach `Math.random`, which devices lack, so the build refuses it.
- It may call functions and `import` files of the game, but not name classes or fields: they exist only during the build.
- It has some 20 KB of memory for all of a class's code, and a second to finish. A call that takes longer stops the game with the error `Logic`: every device runs the same code on the same event, so all would (`JsGame`'s watchdog in `include/bricks/tet/game/js_game.hpp`). The build does not try what `run()` does, so a loop that never ends is found only there.
- The language is that of small devices: no `async`, `.includes()` or `Object.values()`. The build names what it refuses, but not in a device adapter: try that in the simulator.

A number past its field's limits stops at them. Writing what cannot be written, such as a param, stops the game on the device with the error `Logic`.

NOTE: the build cannot check what your JavaScript does, and says so (`GAME1019`).

## See

- [Rules](rules.md): events and actions.
- [Cards](cards.md): what a host's screen knows about a card.
- [Console](console.md): `TET OUTPUT`, a board's text, and `state`.
- [Your first game](tutorial.md): a device adapter, step by step.
