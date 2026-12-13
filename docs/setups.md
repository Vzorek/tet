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

## Bundles

A *bundle* is one file, `<name>.tet-bundle`, that passes a game on: its package, and, if it likes, setups of it. The organizer opens it
in [the app](app.md#bundles) or on the [admin page](admin.md#prepare), which installs the game on the root and takes its setups; the
first setup is then made ready.

It is JSON, and a person can read all but the game:

```json
{
  "format": "tet-bundle",
  "version": 1,
  "game": "RwAB…",
  "setups": [
    {
      "number": 1, "name": "Foxes and owls", "game": "flag-race",
      "values": "rounds=3", "devices": "name=A player", "cards": "",
      "prepared": { "name": "Foxes and owls", "values": "rounds=5", "devices": "name=A player", "cards": "" },
      "icons": "020000000001 star #d32f2f"
    }
  ]
}
```

- **`format`**, **`version`**: what the file is, and the version of this container, 1. It is not the game's
  [format version](storage.md#format-version): the package keeps that, and the root checks it as it checks any package. A reader
  refuses a bundle of a newer version than its own.
- **`game`**: the package, as `tet build` writes it to `.tet/game.tet`, in base64. At most 64 KiB.
- **`setups`**: none, one, or more, each as `tet build` writes it ([above](#what-the-build-writes)), with two fields more that only
  Prepare writes:
  - **`prepared`**: the setup as Prepare changed it, a patch on the game's own ([setups changed in
    Prepare](app.md#setups-changed-in-prepare)). It comes in as such: *changed here*, with the arrow back to the game's setup.
  - **`icons`**: its [map icons](admin.md#map-icons), a line for each device: its MAC, the icon, the colour.

Opening one asks first. Then the game goes on the root, as installing its package does; each setup comes into the workspace over the
setup of its number, if there is one; and the first is made ready, in a session named after it. A bundle without setups installs the
game alone. A setup for another game than the bundle's is refused, before anything changes.

Who writes them:

- **The Editor**: **File → Export bundle**, the game alone or the game and its setups, as the build makes them.
- **Prepare**: a setup's **More → Export bundle**, the game and this setup as Prepare left it, with its patch and its map icons. The
  game is the package that this page last put on the root, by installing it, by **▶**, or by opening a bundle
  (`tet-game-packages-<mode>` in the browser): the root cannot give a game back.
- **`tet bundle`**, from a project ([the `tet` command](tet.md#tet-bundle-folder)).

`writeBundle` and `readBundle` in `admin/web/setups.js` write and read them, for Studio, the admin page and `tet` alike; that file is
served by every host of the admin page already. `openBundle` and `exportBundle` in `admin/web/app.js` open and export them on the
page.

Why so: the game and a setup are what an organizer needs to be handed, as one file. JSON with the package in base64 needs no zip
library in the browser or in Node, and a setup in it stays readable. The setup inside is the same as the one
`tet build` writes, so nothing else has to learn a new format. The map icons and Prepare's patch went in because they are the admin
page's own, and cheap to carry; the map's picture and the places of devices did not. Making the first setup ready follows **▶**,
which does the same; it is to revisit, as is one bundle holding several setups.

## See

- [Admin page](admin.md#setups): loading a setup, and changing it.
- [Sessions](sessions.md): how devices get a setup.
- [Storage](storage.md#setup): a setup on a device.
- [The app](app.md#bundles): opening and exporting bundles.
