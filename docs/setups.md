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
- **`values`**: the values of `defineGame`'s `params`, each list of [`setup.names`](rules.md), and the links of each
  [graph](#graphs), by its name.
- **`devices`**: one row for each device that needs its own values or class.
  - **`name`**: the name the device was given ([devices](devices.md)), 1 to 12 letters, digits, `-` or `_`. Or **`mac`**: its MAC, 12 hexadecimal digits.
  - **`class`**: the class it plays. Without it, the device plays the class it has.
  - **`values`**: its class's setup values.
- **`cards`**: rows for [cards](cards.md#which-card-is-what). A card takes the row with its number first, else the first row with its colour or marking.
  - **`uid`**: the card's number, 12 hexadecimal digits without the `04` at its start. Or **`colour`** (0 to 255) and **`marking`** (0 to 65535), one or both.
  - **`class`**: a guest class. It is needed.
  - **`values`**: its class's setup values.

A value is a number, or one of the names its param gives: a label of `setup.number(range, { values })`, `true` or `false` for `setup.Flag()`, a name of the list of a `setup.key`. A name of a list has no spaces or commas.

### Graphs

A `setup.graph(<names>, { edges: { max } })` of the game ([rules](rules.md#params)) is a fixed network between the
names of a list. The setup gives its links as pairs, each link working both ways:

```ts
values: { routers: ["A", "B", "C"], network: ["A-B", "B-C"] },
devices: [{ name: "A", class: "router" }, { name: "B", class: "router" }, { name: "C", class: "router" }],
```

A row does not give the values that come from it; the setup tool works them out for the row (`derivedValues` in
`ts/analysis/setup-file.ts`) and writes them in it, as the admin page takes them:

- **`setup.fromIdentifier(<name>, <names>)`**: the position of the row's name in the list, from 0. The row must match by
  a name of the list.
- **`<graph>.neighbours(<node>)`**: a bit for each name linked to the row's node, bit `i` for the `i`-th name: `B` above
  gets `5`, for `A` and `C`.

A row without a class gets the values of every class a device may play that reads them, for whichever it plays; a
name that is in none of their lists gets none.

The graph itself goes to no device: each device has only its own row. On the admin page these are values of the rows
like any other, which the organizer may change by hand.

## What the build checks

TypeScript checks the names of classes, and the values of params. `tet build` then checks that the setup fits the game, as the root does:

- every value is one the game has, in its range;
- the game gets all its values, and each class with a class in its row gets all of its own;
- each list of names has as many names as `setup.names({ min, max })` allows, all different;
- each graph's links are pairs of its names, none twice (either way round), none from a name to itself, at most its
  `edges.max`;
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

A *bundle* is one file, `<name>.tet-bundle`, that passes a game on with everything about its setups: its package, and, if it likes,
setups of it, each with what Prepare made of it. The organizer opens it in [the app](app.md#bundles) or on the
[admin page](admin.md#prepare), which installs the game on the root, takes its setups and makes ready again those that were.

It is JSON, and a person can read all but the game and the pictures:

```json
{
  "format": "tet-bundle",
  "version": 2,
  "game": "RwAB…",
  "setups": [
    {
      "number": 1, "name": "Foxes and owls", "game": "flag-race",
      "values": "rounds=3", "devices": "name=A player", "cards": "",
      "prepared": { "name": "Foxes and owls", "values": "rounds=5", "devices": "name=A player", "cards": "" },
      "ready": true,
      "icons": "020000000001 star #d32f2f",
      "maps": [{ "name": "Playing field", "type": "image/jpeg", "picture": "/9j/4AAQ…" }, { "name": "Cellar" }],
      "places": [{ "device": "020000000001", "map": "Playing field", "x": 2500, "y": 6000 }]
    }
  ]
}
```

- **`format`**, **`version`**: what the file is, and the version of this container, 2. It is not the game's
  [format version](storage.md#format-version): the package keeps that, and the root checks it as it checks any package. A reader
  refuses a bundle of another version than its own, newer or older.
- **`game`**: the package, as `tet build` writes it to `.tet/game.tet`, in base64. At most 64 KiB.
- **`setups`**: none, one, or more, each as `tet build` writes it ([above](#what-the-build-writes)), with these fields more, each left
  out where there is nothing to say:
  - **`prepared`**: the setup as Prepare changed it, a patch on the game's own ([setups changed in
    Prepare](app.md#setups-changed-in-prepare)). It comes in as such: *changed here*, with the arrow back to the game's setup.
  - **`ready`**: `true` if a game was made ready of it: opening the bundle makes one ready of it again.
  - **`icons`**: its [map icons](admin.md#map-icons), a line for each device: its MAC, the icon, the colour.
  - **`maps`**: the maps that its devices are placed on, at most 8, by name (at most 32 bytes, as the root's notes keep it), each with its
    picture if it has one: `type` PNG, JPEG or WebP, and `picture`, the bytes as the workspace keeps them, at most 32 KiB, in base64.
    A picture is in the bundle once for each setup that places devices on its map.
  - **`places`**: where its devices stand, as the root's [notes](storage.md#notes) of the setup say: a device's MAC, the map, and
    `x` and `y` in ten-thousandths of the map's width and height, 0 to 10000. Each map is one of `maps`.

Opening one asks first. Then:

1. The game goes on the root, as installing its package does.
2. Each setup comes into the workspace over the setup of its number, if there is one, with its patch and its map icons.
3. Each map picture goes to the workspace's map of that name, or to a new map of it.
4. Where a setup has `places`, they go into the root's notes of its number, loaded or not, in place of the places there; a setup
   without them leaves the notes as they are.
5. Each setup that was ready is made ready, in a session named after it, unless it has one that was neither changed nor played
   since. The first of them goes on the root, as **▶** does; the others wait in Prepare, under their setups.

A bundle without setups installs the game alone. A setup for another game than the bundle's is refused, before anything changes.

A bundle is at most 4 MiB (`bundleLimit` in `admin/web/setups.js`). One larger is neither written nor opened: the page and Studio
say *bundle too large*. The pictures make up most of it: a workspace whose 16 setups each place devices on 8 maps with pictures of
32 KiB exceeds it, so export one with fewer pictures.

Who writes them:

- **The Editor**: **File → Export bundle**, the game alone or the game and its setups, as the build makes them; the first setup is
  `ready`.
- **Prepare**: a setup's **More → Export bundle**, the game and every setup of it in the workspace, each as Prepare left it. The
  game is read back from the root, the build of it that the root plays (`package` of [the root's side](admin-internals.md#talking-to-the-root));
  the places from the root's notes of each setup (`places`); the pictures from the workspace (`map-image`). It needs the root
  connected.
- **`tet bundle`**, from a project ([the `tet` command](tet.md#tet-bundle-folder)); the first setup is `ready`.

`writeBundle` and `readBundle` in `admin/web/setups.js` write and read them, for Studio, the admin page and `tet` alike; `toBundled`
and `fromBundled` turn a workspace's setup and the game's own into a bundle's setup and back, and `readyFirst` marks the first of a
build's setups. That file is served by every host of the admin page already. `openBundle`, `bundleMaps`, `bundlePlaces` and
`exportBundle` in `admin/web/app.js` open and export them on the page.

Why so: the game and its setups are what an organizer needs to be handed, as one file, and everything Prepare did to them is part
of that. JSON with the package and the pictures in base64 needs no zip library in the browser or in Node, and a setup in it stays
readable. The setup inside is the same as the one `tet build` writes, so nothing else has to learn a new format. A picture is kept
per setup rather than once for the file, so that each setup can be read alone; it is at most 32 KiB, as the workspace keeps it. The
game is read back from the root, rather than kept in the browser, so that the bundle has the very build that the root plays, from
any browser. Reading and writing the notes of a setup that is not loaded takes no new firmware: the proxy reads and stores the notes
object with the library's own commands.

## See

- [Admin page](admin.md#setups): loading a setup, and changing it.
- [Sessions](sessions.md): how devices get a setup.
- [Storage](storage.md#setup): a setup on a device.
- [The app](app.md#bundles): opening and exporting bundles.
