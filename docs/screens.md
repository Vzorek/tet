# Screens, buttons and JavaScript

A *device adapter* joins a class to a type of device: it turns buttons into events and state into a picture. One file for each class and device type:

```
adapters: {
  player: { rg_box: "./player-rg_box.ts", generic: "./player-generic.ts" },
}
```

`generic` is for Studio's simulator. A class plays only on the device types it has a file for (the root needs none); one file may serve several.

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

`on` has a function for each button, by its name. It returns an event of the game, or nothing. It gets the device's clock in ms, and for a [card](cards.md) its host's id.

- **`rg_box`**: `primary`, `secondary` and `back`, its buttons on the screen; `tick`, once a second.
- **`semaphore`**, **`s3-root`**: `tap` and `light`, for now only from the [console](console.md).
- **`logic2`**: `left_up`, `left_down`, `left_left`, `left_right`, `left_enter`, and the same with `right_`.
- **`robodeck`**: `boot`, and `up`, `down`, `left`, `right` of a D-pad module.
- **`generic`**: any name. Each becomes a button in the simulator.

### `game.events.<event>([<value>, ...])`

Values in the order of their names in the alphabet: with `{ team, amount }`, first the amount.

## Screens

### `render(paused, now, reason)`

Returns what to show, as text. It runs when something changed, and once a second. `now` is the device's clock in ms.

It may read:

- **`game.state.<field>.get()`**: the class's own state. A list has `size()`, `at(<index>)`, `last()`, `has(<value>)`.
- **`game.params.<name>.get()`**: its params.
- **`game.global.<name>.get()`**: a shared value. **`game.environment.<name>.get()`**: an environment `Flag` or `GCounter`.
- **`game.time.get()`**: how long the game has run, in ms.
- **`game.scheduled("<timer>").get()`**: when a timer ends, in game time; `undefined` while it is not running.

A variable of the file, such as an open menu, lives on this device until it restarts. The game never sees it.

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

### The Logic board

A `logic2` has two LED strips. Draw on them with `devices/logic2/screen.js`, and return `show()`:

```
import { display, status, show } from "../../../devices/logic2/screen.js";

const green = { r: 0, g: 255, b: 0 };

render: paused => {
  display.clear();
  for (let x = 0; x < game.state.power.get() / 10; x++) display.set(x, 9, green);  // a bar that grows
  status.set(0, paused ? { r: 255, g: 0, b: 0 } : { r: 0, g: 0, b: 0 });
  return show();
}
```

- **`display.set(x, y, { r, g, b })`**: an LED of the 10×10, column `x` from the left and row `y` from the top, 0 to 9. Values 0 to 255.
- **`status.set(i, { r, g, b })`**: one of the 5 LEDs on top, `i` from the left, 0 to 4.
- **`display.clear()`**, **`status.clear()`**: all dark.
- **`show()`**: what `render` returns.

What is drawn stays until it is changed, also between renders.

`show()` returns `{"status": ..., "display": ...}`, 6 hex digits (`rrggbb`) for each LED in the strip's wiring order: the 10×10 row by row from the top left, LED `y * 10 + x`. Instead of the digits, `#rrggbb` sets a whole strip. A strip left out is dark. So are both for plain text, or for a text of another length.

### The RoboDeck

A `robodeck` has a 64×64 LED panel. Draw on it with `devices/robodeck/screen.js`, and return `show()`:

```
import { display, show } from "../../../devices/robodeck/screen.js";

const green = { r: 0, g: 255, b: 0 };

render: paused => {
  display.clear();
  display.rect(0, 60, game.state.power.get() * 64 / 100, 4, green);  // a bar that grows
  if (paused) display.set(32, 32, { r: 255, g: 0, b: 0 });
  return show();
}
```

- **`display.set(x, y, { r, g, b })`**: a pixel, column `x` from the left and row `y` from the top, 0 to 63. Values 0 to 255.
- **`display.rect(x, y, w, h, { r, g, b })`**: `w` × `h` pixels from `x`, `y`. What is off the panel is left out.
- **`display.clear()`**: all black.
- **`show()`**: what `render` returns.

What is drawn stays until it is changed, also between renders. A picture has at most 16 colours, black among them; a further colour is drawn as the nearest of them, until `clear()`.

`show()` returns `{"palette": ..., "pixels": ...}`. `palette` is 6 hex digits (`rrggbb`) for each of 1 to 16 colours. `pixels` is all 4096 pixels, row by row from the top left, as runs of one colour: a count, left out for 1, then the colour's letter, `a` for the palette's first to `p` for its sixteenth. `"4096a"` is the whole panel in the first colour. Without `pixels` the panel has the palette's first colour; without `palette`, it is black. Plain text is dark; so is anything else, such as a wrong count.

The runs keep a render short: the deck prints each new one on its console, and a picture of a few shapes takes some hundred bytes.

## Readings

What a button or sensor says at the moment, such as "held down". Declare it in the class:

```ts
export const base = deviceClass({ name: "base", singleton: true });

export const pack = deviceClass({
  name: "pack",
  physical: { trigger: physical.Flag() },
  state: { power: local.number({ min: 0, max: 100 }, 100), parts: local.number({ min: 0, max: 20 }, 0) },
});

pack.every(seconds(1), pack.state.power.subtract(1)).precondition(pack.physical.trigger.atLeast(1));
```

Then fill it in the device adapter:

```
definePoll<typeof pack>((now, hardware) => ({ trigger: hardware.read("button") > 0 }));
```

`definePoll` stands beside `defineAdapter`. It sees the device only, not the game.

- **`rg_box`**: `card` is 1 while a card lies on the reader, `audio` while it plays.
- **`semaphore`**, **`s3-root`**: `button` and `battery`, set from the console.
- **`logic2`**: each button by its event's name, 1 while it is held.
- **`robodeck`**: each button by its event's name, 1 while it is held.
- **`generic`**: any name. Each becomes a button in the simulator, 1 while held.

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
- **`api.add.<value>(<n>)`**, **`subtract`**, **`max`**, **`min`**, **`set`**, **`raise`**: change a [shared](state.md#shared-values) or [environment](state.md#environment-values) value. For a `KeyedCounter`, the key comes first.
- **`api.read.<value>()`**: an environment value, on the root.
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
