# Card trucks

Trucks are guest classes on NFC cards that boxes host; a box runs a truck's events
against the state on its card and journals them as its own
([guests](../../../docs/cards.md)). A card that no setup row names becomes a truck at the
first box it visits (`box.provisions(truck)`).

## The office

The root's class. Its laptop's `shift` button pushes the timeline event `shift` with the shift's
number. A truck applies the shifts it missed at its next visit: it counts them, keeps the last one's
number, and starts its timer `rest`, 60 s. On a card a timer never fires
([cards](../../../docs/cards.md#declaring)): the card only keeps when the rest would end.

## A box

A box is a resident with a card reader. Its buttons (`box-reader.ts`) set its `served` count:

- **`serve`**: one more.
- **`weigh`**: the cargo of the truck on its reader, if that truck carries any.
- **`count`**: the trucks near it.
- **`empty`**: 100, when no truck at all is in reach.

It shows `served`, then the card on its reader: its id once read, or why it was refused, and `done`
once the visit has finished and the card may leave.

The box owns the visit (its `onEnter` and `onLeave`):

- **A truck enters:** the box counts it (`docked`) and notes its cargo (`seen`), which a truck's
  inspection reads later. A truck with more than 10 cargo is laden: a truck that docks right after a
  laden one is also counted in `follows`.
- **Wares change hands:** as a truck docks, the box takes up to two of its wares, as many as the truck
  has (a transaction with `moveUpTo`). A truck with more than 10 cargo, or with no wares, refuses the
  trade and keeps what it has; the box still counts it.
- **A truck leaves** when the reader empties. The box counts it (`undocked`), seeing only its id, so
  it judges it by `seen`, the cargo of the last truck that entered: if that one was laden, it also
  counts a laden departure (`laden`).

## A truck

Its events, from the truck's adapter on the box it visits (`truck-reader.ts`):

- **`load`**: 2 more cargo; the event records the box's id.
- **`unload`**: 2 less cargo, if it has them, which count as delivered; the event records the box's id.
- **`buy`**: one ware from the box it is on, a transaction with the box.
- **`inspect`**: counts an inspection, and notes the cargo its box saw last (`watched`).
- **`visit`**: counts a visit.

It shows `cargo … delivered …`.

## Variants

`card-trucks` runs under a full root in the default mode (`corrections: "pausedCorrectionsOnly"`):
each box sends the root a `V` record per visit, and the root keeps every card's views.
[`card-trucks-partial-inputs`](../../../test/fixtures/card-trucks-partial-inputs/game.ts), a test fixture, is the game under a partial root, with
other rules for its boxes and trucks: an unload sends the office a `delivered` request through the
box's outbox, a box that has served sends a `docked` request from its `onEnter`, and a truck may also
`haggle`; its game.ts says the rest. It uses the box adapter of `test/fixtures/card-trucks-inputs`, the input-driven copy of this game that the host tests run.

## Playing it

`scenario.json` and `players.ts` play it on the simulator ([cards](../../../docs/cards.md#in-the-simulator)): two
truckers drive their trucks between the boxes North and South, load and buy at North, and unload at South. `tet test`
plays its `actions` instead, and checks `expectations.json`.
