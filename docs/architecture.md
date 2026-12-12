# Architecture

How Tet works inside, for those who change it. To make a game, start with the [tutorial](tutorial.md).

```
   game.ts ──compiler──▶ package ──USB──▶ root ──radio──▶ devices
                                           ▲
   admin page ──USB, console───────────────┘
```

A game is written in TypeScript. The [compiler](compiler.md) checks it and turns it into a *package*. The package goes to the root, and by radio from device to device. Each device takes the part of its own class and plays it.

Every device runs the same code and holds its own state. It waits for another only in a transaction or a request.

## A device

`Node` (`include/bricks/tet/node.hpp`) is one device. It holds:

- **`Library`**: the games, setups and sessions it has.
- **`Replicator`**: gets them from the root, one hop away; on the root, gives them out.
- **`Device`**: which game is on, who plays, whether it runs, what time it is. See [sessions](sessions.md).
- **`Airtime`**: the only one who sends by [radio](radio.md).
- **a `Session`**: the game that is being played.
- **the journal**: what must outlive a power cut. See [storage](storage.md).

There are two kinds of `Session`:

- **`PartialSession`**: all games but those below. A device's own state is final.
- **`FullSession`**: games with `corrections: "liveCorrections"`, where the root orders all events and may undo some. See [full root](full-root.md#always).

`PartialSession` has two halves: `LocalPlay` plays the device's class, and on the root `RootPlay` plays the root's. Rules run as JavaScript, in mQuickJS (`game/js_game.hpp`); numbers, checks of ranges, storage and radio are C++.

## One event, from a button to the root

1. The hardware makes an event: `primary`.
2. The `on` of the device adapter turns it into an event of the game: `useShield`.
3. `SessionGame` runs the rule. It reads the state and what neighbors said, checks the conditions, and changes a copy. If the rule refuses or fails, the copy is dropped.
4. The event is written to the journal, with everything it read: inputs, the neighbors' values, readings. Random numbers follow from the session, the device and the event's number. So replaying it gives the same state again.
5. The copy becomes the state. The next `tick` calls `render`, and the screen shows it.
6. The radio tells the neighbors: the device's `neighborhood` values, as often as the game says. Shared values that changed go to everyone.
7. With a full root, the event goes to the root, again and again until the root says it has it. It may take hours, if the device is far away; another device may carry it.
8. The root writes it to its own journal and replays it on its copy of the device. The admin page shows that copy.

A request goes to the root, which runs its own rule for it as it arrives: with a full root inside the event's record, with a partial root on its own. A partial root has no copies of devices. With `"liveCorrections"` it goes [another way](full-root.md#always).

## Who is who

A device's id is its MAC address, six bytes; a card's, six bytes of its UID. Nothing is encrypted or signed: whoever speaks the protocol can play.

## Two devices at once

A transaction is an exchange of messages between neighbors: an *offer*, an *answer* and, if the one who answers gives something, a *confirmation*. Each side keeps in reserve what it is to give, until both are done or the time is up. The two may part in between; the game says whether things are then [lost or doubled](rules.md#transactions). One who made an offer and loses its power forgets it, so then things may double in any case. See `partial/transactions.hpp`.

## Cards

A card holds its own state. A visit reads it, runs its rules on the host, and writes it back, to one of two places on the card in turns, so that one pulled away early keeps its old state. See `guests/card.hpp`.

## See

- [Sessions](sessions.md): which game is on, and the clock.
- [Radio](radio.md): what is sent.
- [Storage](storage.md): what is kept.
- [Full root](full-root.md): what the root does with events.
- [CONTEXT.md](../CONTEXT.md): what the words mean.
