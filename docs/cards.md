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
truck.on("load", transaction({ onPart: "loss" }).moveUpTo(box.state.local.goods, truck.state.local.load, 5)).precondition(box.touch);
```

A truck counts its visits to open boxes. With `load`, it takes up to 5 goods from the box, as many as there are.

## Declaring

A class with `guest: true`. Its hosts are the classes that have an `onEnter` with it. Only a device with a card reader can be a host: an `rg_box`, or a device type that [says so](#device-types).

A card has no radio. So its class has only `local` and `neighborhood` state, and no `every`, `onLeave`, timers, or runtime params. It hears a timeline event at its next visit.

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

While the game is paused, a card can be read but nothing happens. In [provisioning](sessions.md#provisioning) the organizer can set its values while it is held to a host.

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

In its `on`, a handler also gets the host's id: `tap: (now, host) => game.events.load()`. A card held to the reader is a `tap`, unless the host's screen [says otherwise](screens.md#the-rg-box).

The host's `render` hears about the card on its reader:

```
render(paused, now, reason, guestType, guestId, guestRefused)
```

- **`reason`**: `"guestDone"` when all its visits are over and the card may go. Only then is it sure.
- **`guestType`**: `"card"` while one is there.
- **`guestId`**: its number, once it is accepted.
- **`guestRefused`**: why it was refused:
  - `"NoEvent"`: nothing happened, as no rule allowed it or the game is paused.
  - `"NotHosted"`: not a card for this host.
  - `"Unsupported"`, `"Undersized"`, `"Locked"`: not a card that Tet can use, too small for the class, or write-protected.
  - `"Unreadable"`: taken away while it was read, or damaged.
  - `"WrongCard"`, `"WrongLayout"`, `"NoState"`, `"Conflict"`: what is on it makes no sense here, such as a copy of another card.

## Device types

NTAG213, NTAG215 and NTAG216 cards work. The largest class may need an NTAG216; the smallest fits every one.

To say that a device type of your own reads cards: `definePackage({ deviceTypes: { reader: { hosts: ["nfc"] } } })`.

## See

- [Rules](rules.md): `onEnter`, transactions.
- [Screens](screens.md): device adapters.
- [Setups](setups.md): the rows of cards.
- The example games `card-trucks` and `routing-game`.
