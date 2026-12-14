# Screens, buttons and JavaScript

A *device adapter* joins a class to a type of device: it turns buttons into events and state into a picture. One file for each class and device type:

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
  render: paused => (paused ? "Paused" : "Power: " + game.state.power.get()),
}));
```

A tap makes the player's event `jump`. The game then decides whether it may happen.

## Buttons

`on` has a function for each button, by its name. It returns an event of the game, or nothing. It gets the device's clock in ms, and then the event's [parameters](#parameters); for a [card](cards.md), its host's id instead.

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

### `render(paused, now, reason)`

Returns what to show, as text. It runs when something changed, and once a second. `now` is the device's clock in ms. `reason` says why it runs: `"changed"`, `"periodic"`, `"guestDone"` ([cards](cards.md)) or `"tradeFailed"`.

A [trade](rules.md#a-failed-trade) this device started that failed changes no state, so the render hears of it, once: with `"tradeFailed"`, and after the [guest's](cards.md) three arguments the event that started it and why, `"refused"`, `"declined"` or `"noAnswer"`. Of several failures between two renders it hears the last. To show it for a while, keep the time in a variable of the file:

```
let failed = 0, until = 0;
render: (paused, now, reason, guestType, guestId, guestRefused, tradeType, tradeFailure) => {
  if (reason === "tradeFailed") { failed += 1; until = now + 3000; }
  return now < until ? "No deal" : "Gold " + game.state.gold.get() + ", " + failed + " failed";
},
```

It may read:

- **`game.state.<field>.get()`**: the class's own state. A list has `size()`, `at(<index>)`, `last()`, `has(<value>)`.
- **`game.params.<name>.get()`**: its params, and the game's: a class's adapter has those too, though its types name
  only the class's.
- **`game.global.<name>.get()`**: a [value of the game](state.md#values-of-the-game); a `Flag` is 1 once raised. A field of an [entry](state.md#entries) is `game.global["<value>.<name or index>.<field>"]`.
- **`game.time.get()`**: how long the game has run, in ms.
- **`game.left.get()`**: how much game time is left, in ms like `game.time`, until a scheduled pause stops the game, by this device's clock: one the organizer [scheduled](sessions.md#scheduled-starts-and-pauses), or a prepared one of the [schedule](rules.md#schedule); `undefined` while none is scheduled. For a countdown.
- **`game.scheduled("<timer>").get()`**: when a timer ends, in game time; `undefined` while it is not running.

A variable of the file, such as an open menu, lives on this device until it restarts. The game never sees it.

### `provisioning(now, reason)`

What the device shows in [provisioning](sessions.md#provisioning), in place of `render`: for example how to prepare a card. It gets what `render` gets, without `paused`. Without it the device shows the word *Provisioning*, and the card on its reader.

```
provisioning: (now, reason, guestType, guestId) => (guestId === undefined ? "Hold a truck here" : "Truck ready"),
```

### The RG box

An RG box shows plain text as it is. For buttons, return JSON:

```
render: paused => JSON.stringify({
  rg_box: 1,
  title: "Pump",
  body: "Water: " + game.state.water.get(),
  buttons: { primary: { label: "Pump", enabled: !paused }, back: { label: "Stop" } },
})
```

- **`title`**, **`body`**: at most 80 and 2048 bytes. A long body can be scrolled.
- **`buttons`**: `primary`, `secondary` and `back`, from left to right. One without a label is hidden. A label has at most 24 bytes.
- **`popup`**: a panel over the others, with its own title, body and buttons. It stays until a render has none.
- **`sound`**: `{ cue: "points", id: "won" }`, played once, until the cue or the id changes. Cues: `accept`, `beep`, `drop`, `error`, `points`.
- **`card`**: what a card on the reader does, step by step, by the names in the card's `on`. `[{ try: ["primary"] }, { try: ["secondary"], repeat: 3 }]` makes `primary`, then `secondary` up to three times. A step takes the first of its events that the game allows. Without `card`, the card's event is `tap`; with `[]`, cards are ignored.
- **`status`**: the bar on top: `label` (12 bytes) in place of the device's name, `countdownSeconds` in place of the clock.

A text that is too long shows as `Display format error`. So does JSON over 4096 bytes.

`devices/rg_box/screen.js` makes this JSON from a typed view (`screen.d.ts`): `screen({ title, body, buttons, ... })`.

### Screen helpers

Each device type with a screen format has a helper in `devices/<type>/screen.js`, typed by its `screen.d.ts`: `screen(view)` for the RG box, `canvas()` for the [Logic boards](#the-logic-boards) and the [RoboDeck](#the-robodeck), `fill`, `charge` and `show(leds)` for the [semaphore](#the-semaphore). They follow one rule: **`render` returns the screen, and a helper keeps nothing between renders.** Each render builds its screen from the game's state, from nothing: a view, a list of colours, or a canvas made in that render. What a render does not draw is dark, and what it does not play is silent.

A board shows only the last render, and a render runs whenever something changed and once a second. A picture kept from one render to the next would leave the pixels of an earlier render that the next forgot to clear, and would hold a part of the class's small memory ([what it may do](#what-it-may-do)) for the whole game. A canvas lives only during its render.

A game folder that `tet test` or `tet studio` opens holds all its code: `tet` reads only the folder's `.ts` and `.json` files. To use a helper of `devices/` there, copy it into the folder as a `.ts` file, with its types, and import the copy. The example games do so: `routing-game` with `rg-box-screen.ts`, `chords` and `flag-race` with `logic-screen.ts`, `flag-race` also with `robodeck-screen.ts`, `ghostbuster` with `semaphore-screen.ts`. A copy can drift from the original: `ts/test/routing-game.test.ts` checks that the routing game's encodes as the original does, and `ts/test/logic-screen.test.ts`, `ts/test/robodeck-screen.test.ts` and `ts/test/semaphore-screen.test.ts` run their tests on the original and on each copy, and check that a copy declares every type of the helper's `screen.d.ts`.

### The Logic boards

A `logic-v2.0` and a `logic-v2.1` have the same buttons, two LED strips and a buzzer, on other pins. They have the same screen, so one file serves both: name it for the family `logic`, which stands for both device types.

```
adapters: { player: { logic: "./player-logic.ts", generic: "./player-generic.ts" } }
```

The build makes the adapter once for each type, `adapter-player-logic-v2.0.js` and `adapter-player-logic-v2.1.js`; the package holds both. Naming one type, such as `"logic-v2.0"`, serves that board only; naming it beside `logic` is a duplicate, and refused. A family is a name of the build's (`ts/analysis/device-types.ts`), not a device type: no board says it is a `logic`.

Draw on the strips and choose the sound on a canvas of `devices/logic/screen.js`, made in the render, and return its `show()`. In a game folder, import its copy (as above):

```
import { canvas } from "./logic-screen.js";

const green = { r: 0, g: 255, b: 0 };

render: paused => {
  const c = canvas();
  for (let x = 0; x < game.state.power.get() / 10; x++) c.set(x, 9, green);  // a bar that grows
  if (paused) c.status(0, { r: 255, g: 0, b: 0 });
  if (game.state.power.get() === 100) c.play("points", "full");
  return c.show();
}
```

- **`canvas()`**: a new frame, both strips dark and no sound.
- **`c.set(x, y, { r, g, b })`**: an LED of the 10×10, column `x` from the left and row `y` from the top, 0 to 9. Values 0 to 255.
- **`c.status(i, { r, g, b })`**: one of the 5 LEDs on top, `i` from the left, 0 to 4.
- **`c.play(cue, id)`**: one of the RG box's cues, `accept`, `beep`, `drop`, `error`, `points`. The same as the RG box's `sound`, so an adapter of either can be ported to the other.
- **`c.play([[hz, ms], ...], id)`**: tones of your own, the same way: up to 16, each 50 to 10000 Hz, or 0 for a rest, and up to 5000 ms. Values past these are cut to them.
- **`c.show()`**: what `render` returns.

A canvas keeps nothing from another ([screen helpers](#screen-helpers)): each render draws all it shows. A later `play` on the same canvas takes the place of an earlier one; an unknown cue, or an empty id, is no sound. The id keeps only printable ASCII without `"` or `\`, at most 64 bytes.

The board plays a sound once, until the sound or the id changes: renders that return the same sound and id play it once, and a render without it rearms the pair, so that the next one with it plays again. The sound is a part of what `render` returns, not a command, because a render runs whenever something changed and once a second, and the board shows only the last one: a tone queued by one render would be played again by the next, or lost. A sound with an id, as on the RG box, plays exactly once.

`show()` returns `{"status": ..., "display": ..., "sound": ...}`. Each strip is 6 hex digits (`rrggbb`) for each LED in its wiring order: the 10×10 row by row from the top left, LED `y * 10 + x`. Instead of the digits, `#rrggbb` sets a whole strip. A strip left out is dark. `sound` is `{"cue": ..., "id": ...}` or `{"tones": [[hz, ms], ...], "id": ...}`, left out for none. Plain text is dark and silent. Anything else, such as a text of another length, an unknown cue or a tone out of range, is refused whole: both strips dark, no sound.

The board plays each cue as a few short tones from 3 to 4.8 kHz, around the 4 kHz resonance of the v2.1 board's piezo (`cue_tones` in `devices/logic/screen.hpp`); tones of your own far from it are quieter. How loud they are on a v2.0 board is not known (see [Devices](devices.md#logic-v20-and-logic-v21)). A new sound cuts off the one playing. The board has its own two: three short chirps at 4 kHz when the organizer looks for it, and one long 2.8 kHz tone, below every cue, when a hard error stops the game. A cue lasts at most 0.4 s.

### The RoboDeck

A `robodeck` has a 64×64 LED panel. Draw on it on a canvas of `devices/robodeck/screen.js`, made in the render, and return its `show()`. In a game folder, import its copy (as above):

```
import { canvas } from "./robodeck-screen.js";

const green = { r: 0, g: 255, b: 0 };

render: paused => {
  const c = canvas();
  c.rect(0, 60, game.state.power.get() * 64 / 100, 4, green);  // a bar that grows
  if (paused) c.set(32, 32, { r: 255, g: 0, b: 0 });
  return c.show();
}
```

- **`canvas()`**: a new frame, all black, its palette empty.
- **`c.set(x, y, { r, g, b })`**: a pixel, column `x` from the left and row `y` from the top, 0 to 63. Values 0 to 255.
- **`c.rect(x, y, w, h, { r, g, b })`**: `w` × `h` pixels from `x`, `y`. What is off the panel is left out.
- **`c.show()`**: what `render` returns.

A canvas keeps nothing from another ([screen helpers](#screen-helpers)): each render draws all it shows. A frame has at most 16 colours, black among them; a further colour is drawn as the nearest of them.

`show()` returns `{"palette": ..., "pixels": ...}`. `palette` is 6 hex digits (`rrggbb`) for each of 1 to 16 colours. `pixels` is all 4096 pixels, row by row from the top left, as runs of one colour: a count, left out for 1, then the colour's letter, `a` for the palette's first to `p` for its sixteenth. `"4096a"` is the whole panel in the first colour. Without `pixels` the panel has the palette's first colour; without `palette`, it is black. Plain text is dark; so is anything else, such as a wrong count.

The runs keep a render short: the deck prints each new one on its console, and a picture of a few shapes takes some hundred bytes. The canvas keeps the picture as these runs too, so a picture of a few shapes takes little of the class's memory, and only while its render runs; one of many small shapes, or pixels set one by one in many colours, takes more, and the build's render runs only the first frame ([limits](errors.md#limits)).

### The semaphore

A `semaphore` has 12 LEDs. Return their colours with `devices/semaphore/screen.js`. In a game folder, import its copy (as above):

```
import { charge, fill, show } from "./semaphore-screen.js";

render: () => show(charge(game.state.power.get(), 100, "#ff0000")),   // a red bar that grows
```

- **`charge(value, max, colour)`**: `value` of `max` as a bar from LED 0: `round(value × 12 / max)` LEDs are lit, so 0 lights none, `max` all 12, and half of `max` six, for any `max` of at least 1; the rest are dark.
- **`fill(colour)`**: all 12 in one colour.
- **`show(leds)`**: what `render` returns.

A colour is `#rrggbb`. The helpers return a list of 12, which an adapter may change before `show`.

`show()` returns a JSON array of 12 `"#rrggbb"`, LED 0 first, such as `["#ff0000","#000000",...]`. The board dims them to an eighth. Plain text is dark, and still printed on the console; so is anything else, such as 11 colours. Studio's simulator draws the 12 LEDs as a row of dots.

The root's glow, a hard error and the organizer's blink go over the game's colours, on all 12 LEDs ([devices](devices.md#semaphore)).

The format is a list of colours and nothing more, because the board has nothing else to show: no sound, no text. A bar is the one drawing the helper has, because it is what GhostBuster's original firmware drew on the same 12 LEDs.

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

In the simulator, in Studio and `tet test`, a reading nobody has set yet reads 0, as a board's button reads at rest, so a poll can read a button that was never pressed (`RecordingHardware::reading`). On a board, a name the board does not have stops the poll with an error.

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

- It keeps nothing between calls, and has no `Date`, `Math.random` or `fetch`. For chance, take a `random.u32` as an input.
- It may call functions and `import` files of the game, but not name classes or fields: they exist only during the build.
- It has some 20 KB of memory for all of a class's code, and a second to finish.
- The language is that of small devices: no `async`, `.includes()` or `Object.values()`. The build names what it refuses, but not in a device adapter: try that in the simulator.

A number past its field's limits stops at them. Writing what cannot be written, such as a param, stops the game on the device with the error `Logic`.

NOTE: the build cannot check what your JavaScript does, and says so (`GAME1019`).

## See

- [Rules](rules.md): events and actions.
- [Cards](cards.md): what a host's screen knows about a card.
- [Your first game](tutorial.md): a device adapter, step by step.
