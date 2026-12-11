# Your first game

Players bring wood to a campfire, to keep it burning. In half an hour you have it running in the simulator.

This is for those who want to write a game by hand, and know a little TypeScript. Otherwise let an [AI agent](README.md#making-a-game) write it.

[Install `tet`](tet.md#install) and start Studio:

```
tet init campfire
tet studio campfire
```

Studio opens in the browser. In a Studio that is already running somewhere, press **Projects** and create one instead.

## Look around

A new project holds a small game, "Discovery trail". Press **▶ Run**: after some seconds it plays. The dots are devices, the round ones carried by simulated players. Press one: its box shows what its screen shows. Press **1×** to make time go faster, and **Code**, the pen, to go back.

On the left are the files:

- `game.ts`: the rules
- `player-generic.ts`, `base-generic.ts`: buttons and screens
- `scenario.json`: which devices play, and where they stand
- `players.ts`: how the simulated players behave

## The rules

Replace `game.ts` with this:

```ts
import { absent, defineGameParams, definePackage, deviceClass, runtime, seconds, transaction, number } from "./authoring.js";

const game = defineGameParams({ warmth: runtime.number({ min: 0, max: 100 }, 5) });

// The organizer's device.
export const base = deviceClass({ name: "base", singleton: true });

export const fire = deviceClass({
  name: "fire",
  state: { local: { heat: number({ min: 0, max: 100 }, 50) } },
});
fire.every(seconds(1), fire.state.local.heat.subtract(1));

export const player = deviceClass({
  name: "player",
  state: { local: { wood: number({ min: 0, max: 5 }, 0) } },
});
player.on("chop", player.state.local.wood.add(1)).precondition(absent(fire.near));

player.onEnter(fire.near, transaction({ onPart: "loss" })
  .request(player.state.local.wood.atLeast(1), player.state.local.wood.subtract(1))
  .response(fire.state.local.heat.add(game.params.warmth)));

export default definePackage({
  root: "full",
  classes: [base, fire, player],
  adapters: {
    base: { generic: "./base-generic.ts" },
    fire: { generic: "./fire-generic.ts" },
    player: { generic: "./player-generic.ts" },
  },
});
```

There are three kinds of devices, the *classes*. Each has its own state:

- A **fire** cools down by one every second, from 50 to 0.
- A **player** who chops gets a piece of wood, but not near the fire. Five is the most: a field never leaves its limits.
- When a player comes near the fire, they [trade](rules.md#transactions): one piece of wood for 5 heat.
- The **base** is the organizer's. Every game has one such device, which runs it.

`warmth` is a number that you can change while the game runs.

## Screens and buttons

Replace `player-generic.ts`:

```ts
import { defineAdapter } from "./authoring.js";
import type { player } from "./game.js";

defineAdapter<typeof player>(game => ({
  on: { chop: () => game.events.chop() },
  render: () => "Wood: " + game.state.wood.get(),
}));
```

And make a new file, `fire-generic.ts`:

```ts
import { defineAdapter } from "./authoring.js";
import type { fire } from "./game.js";

defineAdapter<typeof fire>(game => ({
  on: {},
  render: () => "Heat: " + game.state.heat.get(),
}));
```

Press **Build game**. Under the code stands what is wrong, if something is; press it to go there.

## Who plays

Replace `scenario.json`. The map is 80 by 60 metres; near means 10 metres.

```json
{
  "seed": 7,
  "duration": 600000,
  "touch": 4,
  "near": 10,
  "devices": [
    { "name": "Base", "className": "base", "x": 40, "y": 57 },
    { "name": "Fire", "className": "fire", "x": 40, "y": 30 },
    { "name": "Ann", "className": "player", "player": "woodcutter", "x": 30, "y": 50 },
    { "name": "Ben", "className": "player", "player": "woodcutter", "x": 50, "y": 50 }
  ],
  "actions": []
}
```

And `players.ts`:

```ts
import type { Players } from "./schwi.js";

const forest = (x: number, y: number) => ({
  position: { x, y },
  dwellSeconds: { min: 1, max: 3 },
  transitions: { fire: 1 },
});

export default {
  woodcutter: {
    objectives: {
      west: forest(20, 20),
      east: forest(60, 40),
      fire: { position: "Fire", dwellSeconds: { min: 1, max: 3 } },
    },
    speed: { min: 1, max: 2 },
    onObjectiveReached(player, place) {
      if (place !== "fire") player.press("chop");
    },
  },
} satisfies Players;
```

A woodcutter walks to a forest, chops, and walks to the fire.

## Play

Press **▶ Run**, then **1×** until it says 10×. Press the fire's dot: it goes out, after about a minute. One piece of wood is not worth enough.

Help them:

1. Open the panel on the right. Under *Game values*, set `warmth` to 30 and press Enter. Now the fire lasts.
2. Press Ann's dot, then the hand in her box. She is yours: pull her dot, and press her button. Press the hand again, and she goes on alone.
3. Press the pen. In `players.ts`, let them chop five times. In `game.ts`, let them give five pieces at once, with `atLeast(5)` and `subtract(5)`, and make `warmth` 25.

Like this you find the numbers that make a game fun, before anybody goes outdoors.

## More about the simulator

### `scenario.json`

- **`devices`**: each with its `name`, `className`, and place in metres. `player` is a kind from `players.ts`. `values` are its setup values. `joinsAt` and `leavesAt`, in seconds, are for one who comes late or goes home.
- **`values`**: the game's setup values.
- **`touch`**, **`near`**: in metres. With them, the radio reaches everyone.
- **`field`**: `{ "width": 80, "height": 60 }`.
- **`seed`**: the same number plays the same game.

### `players.ts`

Each kind of player has `objectives`, a `speed` in metres a second, and:

- **`onObjectiveReached(player, place)`**: what to do there.
- **`strategy(player, place)`**: where to go next, by weight: `{ fire: 3, west: 1 }`. Without it, the objective's `transitions`, or anywhere.

A `player` can `press(<button>)`, `hold(<button>)` and `release(<button>)`. It knows its `state`, what its screen has `shown`, the `time`, what it last `saw(<device>)` show, and a `random()` number.

NOTE: give the game `root: "full"`. With a partial root the simulator shows the dots, but not their state.

## On real devices

1. If the devices do not have Tet yet, [put it on them](devices.md#building).
2. Give each class a file for your type of device, next to `generic`: [screens](screens.md).
3. Press **Export package**, and [run the game](admin.md) from the admin page.

## See

- [Rules](rules.md): everything a rule can say.
- [State](state.md): what devices share.
- [Errors](errors.md): what the build says.
- The example games in `ts/games/`; `ghostbuster` is a bigger one.
