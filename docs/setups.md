# Setups

A *setup* says what a game needs to know before it starts: the game's values, and which devices and cards play what, with what values. Each setup has a number from 1 to 65535; devices know it by that number and by the hash of its contents, so an edited setup reaches them ([sessions](sessions.md#the-register)).

A setup is a TypeScript file beside the game: `setup.ts`, or one file for each in `setups/`, such as `setups/long-day.ts`. The organizer loads it on the [admin page](admin.md#setups), and may change its values there.

## A setup file

```ts
import { defineSetup } from "./authoring.js";
import * as rules from "./game.js";

export default defineSetup(rules, {
  number: 1,
  name: "Foxes and owls",
  values: { rounds: 3, teamNames: ["Foxes", "Owls"] },
  devices: [
    { name: "A", class: "player", values: { team: "Foxes" } },
    { mac: "020000000001", class: "charger" },
  ],
  cards: [
    { colour: 2, class: "truck", values: { load: 3 } },
    { uid: "0a0b0c0d0e0f", class: "truck" },
  ],
});
```

- **`number`**: 1 to 65535. Two setups of one game have different numbers.
- **`name`**: what the admin page shows. Without it, the name of the file.
- **`values`**: the values of `defineGame`'s `params`, and each list of [`setup.names`](rules.md), by its name.
- **`devices`**: one row for each device that needs its own values or class.
  - **`name`**: the name the device was given ([devices](devices.md)), 1 to 12 letters, digits, `-` or `_`. Or **`mac`**: its MAC, 12 hexadecimal digits.
  - **`class`**: the class it plays. Without it, the device plays the class it has.
  - **`values`**: its class's setup values.
- **`cards`**: rows for [cards](cards.md#which-card-is-what). A card takes the row with its number first, else the first row with its colour or marking.
  - **`uid`**: the card's number, 12 hexadecimal digits without the `04` at its start. Or **`colour`** (0 to 255) and **`marking`** (0 to 65535), one or both.
  - **`class`**: a guest class. It is needed.
  - **`values`**: its class's setup values.

A value is a number, or one of the names its param gives: a label of `setup.number(range, { values })`, `true` or `false` for `setup.Flag()`, a name of the list of a `setup.key`. A name of a list has no spaces or commas.

## What the build checks

TypeScript checks the names of classes, and the values of params. `tet build` then checks that the setup fits the game, as the root does:

- every value is one the game has, in its range;
- the game gets all its values, and each class with a class in its row gets all of its own;
- each list of names has as many names as `setup.names({ min, max })` allows, all different;
- a class that reads `setup.fromIdentifier` matches by a name or colour among its labels.

A mistake is `GAME1024`, at the row and value that are wrong. A device row without a class can only be checked when the device joins.

## What the build writes

`tet build` writes each setup to `.tet/setups/<number>.json`, as the admin page takes it:

```json
{
  "number": 1,
  "name": "Foxes and owls",
  "game": "flag-race",
  "values": "rounds=3 teamNames=Foxes,Owls",
  "devices": "name=A player team=0\n020000000001 charger",
  "cards": "colour=2 truck load=3\nuid=0a0b0c0d0e0f truck"
}
```

These are the rows of the setup form on the admin page. Values that have names are numbers here.

## See

- [Admin page](admin.md#setups): loading a setup, and changing it.
- [Sessions](sessions.md): how devices get a setup.
- [Storage](storage.md#setup): a setup on a device.
