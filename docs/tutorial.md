# Your first game

Players bring wood to a campfire, to keep it burning. In half an hour you have it running in the simulator.

This is for those who want to write a game by hand, and know a little TypeScript. Otherwise let an [AI agent](README.md#making-a-game) write it.

[Install `tet`](tet.md#install) and start Studio:

```
tet init campfire
tet studio campfire
```

The app opens in the browser, in **Prepare**. Press the pen at the top right, **Editor**: that is Studio, where the game is written. In a Studio that is already running somewhere, choose **File → New project…** instead.

## Look around

A new project holds a small game, "Discovery trail". Press **▶** at the top right, *Build and run* (F5), with the flask beside it, *simulated devices*: after some seconds it plays, in **Play**, the eye. The dots are devices, the round ones carried by simulated players. Press one: its box shows its state. Press **1×** to make time go faster, and the pen, **Editor**, to go back. [The app](app.md) says more about its modes.

On the left are the files:

- `game.ts`: the rules
- `player-generic.ts`, `game-generic.ts`: buttons and screens
- `scenario.json`: which devices play, and where they stand
- `players.ts`: how the simulated players behave
- `setup.ts`: which box plays what, outdoors

## The rules

Replace `game.ts` with this:

```ts
import { absent, defineGame, definePackage, deviceClass, runtime, seconds, transaction, number } from "./authoring.js";

export const game = defineGame({ params: { warmth: runtime.number({ min: 0, max: 100 }, 5) } });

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

player.onEnter(fire.near, transaction({ onPart: "assumeFailed" })
  .request(player.state.local.wood.atLeast(1), player.state.local.wood.subtract(1))
  .response(fire.state.local.heat.add(game.params.warmth)));

export default definePackage({
  root: "full",
  classes: [fire, player],
  adapters: {
    game: { generic: "./game-generic.ts" },
    fire: { generic: "./fire-generic.ts" },
    player: { generic: "./player-generic.ts" },
  },
});
```

There are two kinds of devices, the *classes*. Each has its own state:

- A **fire** cools down by one every second, from 50 to 0.
- A **player** who chops gets a piece of wood, but not near the fire. Five is the most: a field never leaves its limits.
- When a player comes near the fire, they [trade](rules.md#transactions): one piece of wood for 5 heat.

The **game** is what they share. The organizer's device, the *root*, runs it.

`warmth` is a number that you can change while the game runs.

## Screens and buttons

Replace `player-generic.ts`:

```ts
import { defineAdapter } from "./authoring.js";
import type { player } from "./game.js";

defineAdapter<typeof player>(game => ({
  on: { chop: () => game.events.chop() },
  render: (event, api) => api.text("Wood: " + game.state.local.wood.get()),
}));
```

And make a new file, `fire-generic.ts`:

```ts
import { defineAdapter } from "./authoring.js";
import type { fire } from "./game.js";

defineAdapter<typeof fire>(game => ({
  on: {},
  render: (event, api) => api.text("Heat: " + game.state.local.heat.get()),
}));
```

`setup.ts` says which box plays what on real devices: the box named *Fire* is the fire, and the organizer makes players of the others. Replace it too, as the one that is there is of the example ([setups](setups.md)):

```ts
import { createSetup } from "./authoring.js";
import * as rules from "./game.js";

const setup = createSetup(rules, { number: 1, name: "Campfire" });

setup.materialize(rules.fire).linkByName("Fire");
setup.materialize(rules.player).linkManually();

export default setup;
```

Press **Build**, the hammer beside ▶ (Ctrl+B). Under the code stands what is wrong, if something is; press it to go there.

## Who plays

▶ plays the setup of `scenario.json` on simulated devices; those of `setup.ts` stand beside it in Prepare, to be made ready by hand. Replace `scenario.json`. The map is 80 by 60 metres; near means 10 metres.

```json
{
  "seed": 7,
  "duration": 600000,
  "touch": 4,
  "near": 10,
  "devices": [
    { "name": "Base", "className": "game", "x": 40, "y": 57 },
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

Delete `expectations.json`, if it is there: it is what [`tet test`](tet.md#tet-test-folder) checks in the example.

## Play

Press **▶**, then **1×** until it says 10×. Press the fire's dot: it goes out, after about a minute. One piece of wood is not worth enough.

Help them:

1. Open the panel on the right. Under *Game values*, set `warmth` to 30 and press Enter. Now the fire lasts.
2. Press Ann's dot, then the hand in her box. She is yours: pull her dot, and press her button. Press the hand again, and she goes on alone. A player who carries cards has a card icon for each: at a station with a reader, press it twice to hold the card there, and once more to take it away.
3. Press the pen, **Editor**. In `players.ts`, let them chop five times. In `game.ts`, let them give five pieces at once, with `atLeast(5)` and `subtract(5)`, and make `warmth` 25.

Like this you find the numbers that make a game fun, before anybody goes outdoors.

## More about the simulator

### `scenario.json`

- **`devices`**: each with its `name`, `className`, and place in metres. `player` is a kind from `players.ts`. `values` are its setup values: the keys of its class's setup row, also those that the setup tool would work out, as a router's place from `setup.fromIdentifier` or its links from `<graph>.neighbours`, given as numbers; ▶ refuses one that its class does not have (`scenarioMistakes` in `studio/src/scenario.ts`, `keysOfRows` in `studio/src/scenario.ts`). `joinsAt` and `leavesAt` are for one who comes late or goes home: in seconds after the game first starts, its device is switched on, or off. One with `joinsAt` is off until then. Studio and [`tet test`](tet.md#tet-test-folder) play them alike (`step` in `studio/simulator/game.js`, `simulate` in `tooling/src/engine.mjs`); an input to a device while it is off is a mistake of the scenario. `deviceType` picks its [device adapter](screens.md), `generic` if left out. `identifier` is its [persistent name](console.md), which its setup row then matches, for `setup.fromIdentifier`. `cards` are the [cards](cards.md#in-the-simulator) a player carries. `"device": false` is a player who carries no device, only cards: it has no class and nothing on the radio.

  **Known limitation, to change:** a simulated player either is a device, with the cards it carries, or, with `"device": false`,
  carries only cards; no player carries two devices. The planned model separates players from the devices and cards they carry: each
  player has an inventory, which holds any number of devices and cards.
- **`cards`**: loose cards, which every player may hold to a reader.
- **`values`**: the game's setup values, and a list of names for a `setup.names` as a list: `"routers": ["A", "B", "C"]`. A list the scenario does not give is `"1"`, `"2"` and so on, as few as the game takes. A [graph](setups.md#graphs) is its links: `"network": ["A-B", "B-C"]`. [`tet test`](tet.md#tet-test-folder) then works out each device's values as a setup's rows get them (`scenarioValues` in `ts/analysis/scenario-values.ts`): from its `identifier`, its place in a list read by `setup.fromIdentifier`, and its node's `neighbours`. A device may still give them itself, but only as they are worked out. Studio's ▶ and an agent's session work them out alike, from the build's metadata, before the simulated devices get the scenario (`played` in `studio/src/main.ts`, `parsed` in `tooling/src/session.mjs`).
- **`touch`**, **`near`**: in metres. With them, the radio reaches everyone.
- **`tickMs`**: every device's hardware posts the input `tick` this often, as an [`rg_box`](screens.md) does each second.
- **`field`**: `{ "width": 80, "height": 60 }`.
- **`seed`**: the same number plays the same game.

### `players.ts`

Each kind of player has `objectives`, a `speed` in metres a second, and:

- **`onObjectiveReached(player, place)`**: what to do there.
- **`strategy(player, place)`**: where to go next, by weight: `{ fire: 3, west: 1 }`. Without it, the objective's `transitions`, or anywhere.

A `player` can `press(<button>)`, `hold(<button>)` and `release(<button>)`, the buttons of its device's adapter for the device's `deviceType` (`buttonsOf` in `studio/simulator/buttons.js`), and `present(<card>, <station>, <input>)`: hold one of its `cards` to a station at touch distance, for a visit ([cards](cards.md#in-the-simulator)). It knows its `state`, what its screen has `shown`, the `time`, what it last `saw(<device>)` show (its lights, `{"leds":["#rrggbb", …]}` by group, if its render lit any, else its text), and a `random()` number.

The eye in the bar switches between the *god view*, where the dots are where the devices really are and their boxes show their own state, and the *root view*, which shows only what the root knows ([god view and root view](app.md#god-view-and-root-view)). With `root: "partial"`, only the god view shows where the players walk and what their state is.

## On real devices

1. If the devices do not have Tet yet, [put it on them](devices.md#building).
2. Give each class a file for your type of device, next to `generic`: [screens](screens.md).
3. Choose *real devices*, the plug, by the caret beside the flask, and press **▶**: the root gets the game and its setups, and a test session starts ([build and run](app.md#build-and-run)). Or press **Build**, then choose **File → Export package**: it downloads the game, `<name>.tet`, the [names](admin.md#names) of its values, `<name>-names.txt`, and each of its [setups](setups.md), `<name>-setup-<number>.json`, the files `tet build` writes, for the [admin page](admin.md).

## Examples

**File → Open example** opens the games that Studio carries: 👻 [GhostBuster](../ts/games/ghostbuster/README.md) (`ts/games/ghostbuster`, where the players charge every artefact at once, on semaphores with ten simulated players), 🚚 the [routing game](../ts/games/routing-game/README.md), 🚩 [flag race](../ts/games/flag-race/README.md), 🎵 [chords](../ts/games/chords/README.md), 🃏 [card trucks](../ts/games/card-trucks/README.md), 🐍 [Snake](../ts/games/snake/README.md) (`ts/games/snake`, for one [Logic board](devices.md#logic-v20-and-logic-v21)) and 🧭 Discovery trail, the game of a new project. Pointing at one says what it is. They are the files of those folders as Studio was built with them (`studio/src/examples.ts`), so `tet`, which serves that build, has them too. In the browser each opens as a project beside yours, and one that was opened before opens as it was left. Started with `tet studio`, whose one project is its folder, it asks first, then copies the example's files into the folder in place of the game's; the files that `tet init` made for editors and agents (`tsconfig.json`, `authoring.d.ts`, `schwi.d.ts`, `verification/model.ts`) stay.

## Studio

Studio, the app's Editor, has a menu bar at the top, as other editors have; in a narrow window it folds into **☰**. F10, or Alt and the first letter of a menu, opens it from the keyboard; the arrows move, Enter chooses, Escape goes back. The menu bar is `studio/src/menu.ts`, its menus are at the end of `studio/src/main.ts`.

- **File**: *New project…*; *Open project…*, the projects on this browser, to open, duplicate or archive; *Open project file…*, a file that *Export project file* wrote, as a project of its own; *Open recent*; *Open example*; *Save* (Ctrl+S), though Studio saves by itself too; *Save as…*, a copy under another name; *Open bundle…*, a [bundle](setups.md#bundles) on the target; *Export bundle*, the game alone or with its setups; *Export package*; *Export project file*; *Close editor*. Started with `tet studio`, Studio has one folder: File has *Save*, *Reload from disk*, *Open example*, *Open bundle…* and the exports.
- **Edit**: the editor's *Undo*, *Redo*, *Find* and *Replace*, with its keys.
- **Build**: *Build* (Ctrl+B) and *Build and run* (F5), as the hammer and ▶ at the top right, and *Simulated devices* or *Real devices*, where it runs ([the target](app.md#the-target)).
- **View**: shows or hides the files, *Build & verification*, and the panels on the right.
- **Help**: these pages.

As you type, the editor underlines what TypeScript finds wrong, before any build. It sees every `.ts` file of the project, also those not open, so an import of the project's own file by its `.js` name, such as `./router-view.js` for `router-view.ts`, resolves as the build resolves it (`projectLibs` in `studio/src/editor-files.ts`).

## See

- [Rules](rules.md): everything a rule can say.
- [State](state.md): what devices share.
- [Errors](errors.md): what the build says.
- The example games in `ts/games/`; `ghostbuster` is a bigger one.
