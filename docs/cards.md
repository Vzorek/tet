# Cards

An NFC card can play a part in a game: a truck that carries goods, a purse, a key. It has state of its own, kept on the card. It acts only while somebody holds it to a device that reads cards, its *host*. Each time is a *visit*.

```ts
export const box = deviceClass({
  name: "box",
  state: {
    local: { goods: number({ min: 0, max: 99 }, 20) },
    neighborhood: { open: number({ min: 0, max: 1 }, 1) },
  },
});

export const truck = deviceClass({
  name: "truck",
  guest: true,
  state: { local: {
    load: number({ min: 0, max: 10 }, 0),
    visits: number({ min: 0, max: 999 }, 0),
  } },
});

box.provisions(truck);

truck.onEnter(box, (self, host) => guards().when(host.state.open.atLeast(1), self.state.local.visits.add(1)));
const fits = least(least(box.state.local.goods, 5), minus(truck.state.local.load.max, truck.state.local.load));
const load = transaction({ onPart: "assumeFailed", answer: { n: event.u32(0, 5, fits) } });
truck.on("load", load.request(truck.state.local.load.add(load.answer.n)).response(box.state.local.goods.subtract(fits)))
  .precondition(box.touch);
```

A truck counts its visits to open boxes. With `load`, it takes up to 5 goods from the box, as many as there are and fit: the box answers how many and gives them.

## Declaring

A class with `guest: true`. Its hosts are the classes that have an `onEnter` with it. Only a device with a card reader can be a host: an `rg_box`, or a device type that [says so](#device-types).

A card has no radio. So its class has only `local` and `neighborhood` state, and no `every`, `onLeave`, or runtime params. It hears a timeline event at its next visit.

The card keeps its class's params and the game's with its state, each at its width (the build lists them): a param of the game costs every card its bytes. A card that keeps a history keeps it in a [log](state.md#log): the routing truck's eight visit records take 28 B of its 34 B, which fits an NTAG213.

Its rules may start a [timer](rules.md#timers), but on a card a timer never fires: the card keeps when it ends, which its adapter reads with `game.scheduled("<timer>")`, and no visit runs the timer's rule, also once that time has passed (`bayou::Host::run` in `include/bricks/tet/guests/host.hpp` applies the missed timeline events, the `onEnter` and the event, nothing that is due). The build warns at such a timer's rule, which never runs (`GAME1030`).

## A visit

In this order:

1. The card hears the timeline events it missed.
2. The host's `onEnter` for the card runs, or the card's for the host.
3. An event of the card runs, from its [device adapter](#screens-and-buttons). If there are several, each is a visit of its own.
4. The new state is written to the card.

When the card is gone, the host's `onLeave` runs.

Either the host has `onEnter` and `onLeave` for the card, or the card has `onEnter` for the host, not both. They read the other's `neighborhood` state. To change the other, use a [transaction](rules.md#transactions). In a visit it is done at once, and `moveUpTo` moves as much as fits.

While it is held, a card is a [neighbor](rules.md#devices-near-each-other) of its host: the host's other rules read it as they read any device near, with `truck.touch`, `truck.near.count()` or `absent(truck.far)`. Only a visit can change it.

```ts
box.on("close", box.state.neighborhood.open.set(0)).precondition(absent(truck.touch));
```

NOTE: a card taken away too early keeps what it had, and nothing happened. Only in the last moment of writing is that uncertain. Let the screen say when it is done.

NOTE: if the host loses its power after the new state is written to the card and before the host journals its part (`Host::visit` commits the card before the host's own journal), what the card took stays on the card and in the host: it exists twice (test `transaction_cut_after_the_commit`). This is accepted: a cut at that instant is rare, and recording an intent before writing the card would only turn the double into a loss.

While the game is paused, a card can be read but nothing happens. In [provisioning](sessions.md#provisioning) the organizer can set its values while it is held to a host.

A host tells the root which card lies on its reader (`GuestFrame`, `GuestSender`): once it has lain there for 2 seconds, so that a tap costs nothing, then once a minute while it stays, and twice, 10 seconds apart, once it is gone. The root takes the organizer's values for the card while it has heard of it in the last 150 seconds (`Node::correct`).

## Which card is what

The first visit in a session makes a card part of the game. What it becomes, the first that fits:

1. the setup's row with the card's number;
2. the first row of the setup with its colour or marking;
3. the class that the host gives to unknown cards: `<host>.provisions(<class>)`.

A card that fits none is refused. So is one whose class has no business with this host.

`provisions` fits only a class that needs no setup values. A session starts every card anew; nothing is left from the session before.

### `setup.fromIdentifier(<name>, { values })`

The colour of the row that fits the card, as a number: one team's cards red, the other's blue. Every row of such a class then needs a colour.

Colour and marking are numbers written on the card itself, with [`label`](console.md#label-colour-marking). They stay there in all runs and games, until overwritten.

## Screens and buttons

A card's [device adapter](screens.md) belongs to the type of its host, and runs there:

```
adapters: {
  box: { rg_box: "./box-rg_box.ts" },
  truck: { rg_box: "./truck-rg_box.ts" },
}
```

A card laid on an RG box's reader is one visit: the card enters, the classes' `onEnter` run, and the new state is written; whatever the screen shows, a popup too. It makes no event of the card's `on`, which only the simulator's `present` names, with an input such as `load`. A handler there also gets the host's id: `load: (now, host) => game.events.load()`.

The host's [`render`](screens.md#renderevent-api-ctx-dt) hears about the card on its reader:

- **`event.kind`**: `"guestDone"`, with the card as `event.guest`, when all its visits are over and the card may go. Only then is it sure. `"tradeFailed"` when a trade the host started with the card failed, a render of its own after the visit's.
- **`game.guest.get()`**: the card, `{ type, id, refused }`, while one is there:
- **`type`**: `"card"`.
- **`id`**: its number, once it is accepted.
- **`refused`**: why it was refused:
  - `"NoEvent"`: nothing happened, as no rule allowed it or the game is paused.
  - `"NotHosted"`: not a card for this host.
  - `"Unsupported"`, `"Undersized"`, `"Locked"`: not a card that Tet can use, too small for the class, or write-protected.
  - `"Unreadable"`: taken away while it was read, or damaged.
  - `"WrongCard"`, `"WrongLayout"`, `"NoState"`, `"Conflict"`: what is on it makes no sense here, such as a copy of another card.

## Device types

NTAG213, NTAG215 and NTAG216 cards work. The largest class may need an NTAG216; the smallest fits every one.

To say that a device type of your own reads cards: `definePackage({ deviceTypes: { reader: { hosts: ["nfc"] } } })`.

## In the simulator

Simulated players carry cards and hold them to stations. A card is an NTAG in the simulator's memory, which keeps what visits write on it; each visit runs through its host's own `Node::visit`, as on a device (`simulator/engine.cpp`). In `scenario.json` a player carries its cards; loose cards, at the top, are everyone's:

```json
"cards": [{ "name": "Spare" }],
"devices": [
  { "name": "North", "className": "box", "deviceType": "reader", "x": 20, "y": 20 },
  { "name": "Ann", "device": false, "player": "trucker", "x": 25, "y": 25,
    "cards": [{ "name": "Truck 1", "model": "NTAG213", "colour": 2, "className": "truck", "values": {} }] }
]
```

Ann carries no device, only the card (`"device": false`): she walks on the map, but has nothing on the radio. Of a card only `name` is needed. `model` is `NTAG213`, `NTAG215`, the default, or `NTAG216`. `colour` and `marking` are written on the card. With a `className`, the card has a setup row with its `values`, which matches its colour and marking, or else its number; without one, it becomes what its host [provisions](#which-card-is-what).

**Known limitation, to change:** a simulated player either is a device, with the cards it carries, or, with `"device": false`, carries
only cards. The planned model separates players from the devices and cards they carry: each player has an inventory, which holds any
number of devices and cards.

A station has a reader if its class hosts a guest class. In `players.ts`, `player.present("Truck 1", "North", "buy")` holds the card to North, at touch distance, for one visit with the card's input `buy`; left out, the visit has no input, as on a real box, whose reader sends none. The card stays there until the player walks away, or holds it elsewhere; holding it there again is one more visit. As on a device, a card that lies there is visited once more when the session first starts, and when the organizer has new values for it in provisioning.

In Studio, take a player over with the hand: each of its cards, and each loose one, has a card icon. At a station with a reader, press one twice to hold that card there, and once more to take it away.

`tet test` holds cards to stations with the actions `present` and `withdraw` ([tet test](tet.md#tet-test-folder)), from wherever the stations are.

An agent holds a player's card to a station, and takes it away, with the tet MCP server's `simulator_present_card` and `simulator_withdraw_card`, in the app's simulation, as the card icons do ([agents in the app](tet.md#agents-in-the-app)).

The example games `card-trucks` and `routing-game` play so, in Studio (`tet studio ts/games/card-trucks`) and with `tet test`. `simulator/card_tests.mjs` also plays the routing game's players, and `ts/test/card-games-simulated.test.ts` its actions.

## See

- [Rules](rules.md): `onEnter`, transactions.
- [Screens](screens.md): device adapters.
- [Setups](setups.md): the rows of cards.
- The example games `card-trucks` and `routing-game`.
