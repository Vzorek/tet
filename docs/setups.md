# Setups

A *setup* says what a game needs to know before it starts: the game's values, and which devices and cards play what, with what values. Each setup has a number from 1 to 65535; devices know it by that number and by the hash of its contents, so an edited setup reaches them ([sessions](sessions.md#the-register)).

A setup is a TypeScript file beside the game: `setup.ts`, or one file for each in `setups/`, such as `setups/long-day.ts`. The organizer loads it on the [admin page](admin.md#setups), and may change its values there.

## A setup file

```ts
import { createSetup } from "./authoring.js";
import * as rules from "./game.js";

const setup = createSetup(rules, { number: 1, name: "Foxes and owls" });
setup.setParams({ rounds: 3, teamNames: ["Foxes", "Owls"] });

const player = setup.materialize(rules.player);
player.linkByName("A", { team: "Foxes" });
player.linkByName("B", { team: "Owls" });

const charger = setup.materialize(rules.charger);
charger.linkByMarker({ colour: 1, marking: 4 }, { power: 2 });
charger.linkManually({ min: 2, max: 4 }, { power: 1 });

const truck = setup.materialize(rules.truck);
truck.linkByColour(2, { load: 3 });
truck.linkByMarker({ colour: 5, marking: 17 }, { load: 1 });
truck.linkByUid("0a0b0c0d0e0f", { load: 0 });

export default setup;
```

- **`createSetup(rules, { number, name })`**: the setup of the game whose module is `rules`. `number` is 1 to 65535; two
  setups of one game have different numbers. `name` is what the admin page shows; without it, the name of the file. The
  file exports what it returns.
- **`setup.setParams({ ... })`**: the game's values, once: the values of `defineGame`'s `params`, each list of
  [`setup.names`](rules.md), and the links of each [graph](#graphs), by its name.
- **`setup.materialize(<class>)`**: a class of the game, to link devices or cards to it, once for each class. Its link
  calls each take the class's setup values, as an object, after what they link by. TypeScript checks their names and
  values, and offers a guest class only the calls of cards, and a device class only those of devices.
- A device class links devices:
  - **`linkByName(name, values)`**: the device given that persistent name ([devices](devices.md)), 1 to 12 letters,
    digits, `-` or `_`.
  - **`linkByColour(colour, values)`**, **`linkByMarking(marking, values)`** and **`linkByMarker({ colour, marking },
    values)`**: every device of that [colour and marking](devices.md#colour-and-marking), as for cards below.
  - **`linkManually({ min, max }, values)`**: the class expects devices that the organizer links to it by hand, on the
    [admin page](admin.md), from `min` to `max` of them; they take these values. Both counts are optional: `min` is 1
    without it, and without `max` any number will do. It does not limit what the admin page offers: every class a
    device's type can play is offered for it, whatever the setup links. The admin page warns, and only warns, when the
    class has fewer devices than `min` or more than `max`: in the list of devices, and in the question before the game
    starts (`countWarnings` in `admin/web/live.js`). It counts every device that plays the class, linked or joined by a
    row, as the root lists them. A device linked by hand takes the values of this link unless a link of its own (by
    MAC, name or marker) names the same class (`Setup::linked_row`).
  - **`linkByMac(mac, values)`**: the device with that MAC, 12 hexadecimal digits. A fallback, for a device that has
    no name, colour or marking.

  A device takes the link of its MAC first, else of its name, else the first link of its colour or marking, in the
  order the file calls them. A device link's colour and marking are from 1: a device that was never given them has
  colour 0 and marking 0 ([devices](devices.md#colour-and-marking)), and no link may name those, so that such a device
  is never linked by a colour or marking meant for painted ones.
- A guest class links [cards](cards.md#which-card-is-what). A card takes the link of its number first, else the first
  link of its colour or marking, in the order the file calls them:
  - **`linkByColour(colour, values)`**, **`linkByMarking(marking, values)`** and **`linkByMarker({ colour, marking },
    values)`**: by the colour (0 to 255), the marking (0 to 65535), or both, of the card's persistent page.
  - **`linkByUid(uid, values)`**: the card's number, 12 hexadecimal digits without the `04` at its start.

A device that no link names plays the class it has, or waits for the organizer to give it one.

A value is a number, or one of the names its param gives: a label of `setup.number(range, { values })`, `true` or `false` for `setup.Flag()`, a name of the list of a `setup.key`. A name of a list has no spaces or commas.

### Graphs

A `setup.graph(<names>, { edges: { max } })` of the game ([rules](rules.md#params)) is a fixed network between the
names of a list. The setup gives its links as pairs, each link working both ways:

```ts
setup.setParams({ routers: ["A", "B", "C"], network: ["A-B", "B-C"] });
const router = setup.materialize(rules.router);
router.linkByName("A");
router.linkByName("B");
router.linkByName("C");
```

A link does not give the values that come from it; the setup tool works them out for its row (`derivedValues` in
`ts/analysis/setup-file.ts`) and writes them in it, as the admin page takes them:

- **`setup.fromIdentifier(<name>, <names>)`**: the position of the device's name in the list, from 0. The device must
  be linked by a name of the list.
- **`<graph>.neighbours(<node>)`**: a bit for each name linked to the device's node, bit `i` for the `i`-th name: `B`
  above gets `5`, for `A` and `C`.

The graph itself goes to no device: each device has only its own row. On the admin page these are values of the rows
like any other, which the organizer may change by hand.

## What the build checks

TypeScript checks the classes, the link calls each may make, and the values of params. `tet build` then checks that the
setup fits the game, as the root does:

- every value is one the game has, in its range;
- the game gets all its values, and each link all of its class's;
- no two links name the same device, card, colour or marking, and no class is materialized or linked by hand twice;
- a device link's colour and marking are not 0, and a `linkManually`'s `min` is at most its `max`;
- each list of names has as many names as `setup.names({ min, max })` allows, all different;
- each graph's links are pairs of its names, none twice (either way round), none from a name to itself, at most its
  `edges.max`;
- a class that reads `setup.fromIdentifier` is linked by a name or colour among its labels.

A mistake is `GAME1024`, at the call and value that are wrong.

## What the build writes

`tet build` writes each setup to `.tet/setups/<number>.json`, as the admin page takes it:

```json
{
  "number": 1,
  "name": "Foxes and owls",
  "game": "flag-race",
  "values": "teamNames=Foxes,Owls rounds=3",
  "devices": "name=A player team=0\nname=B player team=1\ncolour=1 marking=4 charger power=2\nmanual=2-4 charger power=1",
  "cards": "colour=2 truck load=3\ncolour=5 marking=17 truck load=1\nuid=0a0b0c0d0e0f truck load=0"
}
```

These are the rows of the setup form on the admin page, a link a row, in the order of the calls. Values that have names
are numbers here. `manual=2-4 charger power=1` is the row of `linkManually`: a row that matches no device, which the
organizer may also write by hand: `manual=MIN-MAX`, `manual=MIN-` for no most, or `manual` alone for 1 and no most. The
counts stay on the admin page, for its warnings; the setup that goes to the devices keeps only the class and the values. The admin page keeps the rows as the organizer changes them; they do not go back into the file.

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
  "names": "TETNAMES1 9f86d0…\nclass 0 player\nvalue 0 196609 score\n",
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
- **`names`**: the [names](admin.md#names) of the game's values, the text of `.tet/names.txt`, at most 16 KiB; left out where there are none, or more than that. A bundle
  without them opens as well, and the page then numbers the values. A bundle with the names of another game is refused, before anything changes.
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

1. The game goes on the root, as installing its package does, and its names into the workspace.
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
- **Prepare**: a setup's **More → Export bundle**, the game and every setup of it in the workspace, each as Prepare left it, with
  the game's names if the workspace has them. The game is read back from the root, the build of it that the root plays (`package` of [the root's side](admin-internals.md#talking-to-the-root));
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
