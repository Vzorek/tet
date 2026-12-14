# Card trucks

Trucks are guest classes on NFC cards that boxes host; a box runs a truck's events
against the state on its card and journals them as its own
([guests](../../../docs/cards.md)). A card that no setup row names becomes a truck at the
first box it visits (`box.provisions(truck)`).

## The office

The root's class. Its laptop's `shift` button pushes the timeline event `shift` with the shift's
number. A truck applies the shifts it missed at its next visit: it counts them and keeps the last one's
number. A truck has no timer: on a card a timer never fires ([cards](../../../docs/cards.md#declaring)), so the
truck's class times nothing.

## A box

A box is a resident with a card reader, which starts with 4 wares. Its buttons (`box-reader.ts`) set its `served` count:

- **`serve`**: one more.
- **`weigh`**: the cargo of the truck on its reader, if that truck carries any.
- **`count`**: the trucks near it.
- **`empty`**: 100, when no truck at all is in reach.

It shows `served`, the trucks `docked`, its `wares` and the cargo it `received`, then the card on its reader: its id once read, or why it was refused, and `done`
once the visit has finished and the card may leave.

The box owns the visit (its `onEnter` and `onLeave`):

- **A truck enters:** the box counts it (`docked`) and notes its cargo (`seen`). A truck with more than 3 cargo is
  laden: a truck that docks right after a laden one is also counted in `follows`. Every count stops at its maximum
  and the visit goes on: no count guards the visit.
- **The visit is one transaction**, which the box starts as the truck docks. The truck unloads its whole cargo, which
  counts as `delivered` on the truck and as `received` at the box; the box keeps no cargo and has room for all of it.
  Then the box loads as much of its `wares` as the emptied truck has room for, `least(wares, cargo.max)`, which it
  offers as a number the truck writes. The visit counts on the truck (`visits`) and as an inspection, which notes the
  box's `seen` (`watched`). An empty truck at an empty box moves nothing both ways, and its visit still counts.
- **A truck leaves** when the reader empties. The box counts it (`undocked`), seeing only its id, so
  it judges it by `seen`, the cargo of the last truck that entered: if that one was laden, it also
  counts a laden departure (`laden`).

## A truck

Its one event, from the truck's adapter on the box it visits (`truck-reader.ts`):

- **`buy`**: one ware from the box it is on into its cargo, a transaction with the box. A box with no wares, or a
  truck with no room, refuses it.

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
truckers drive their trucks between the boxes North and South; each visit unloads and loads, and at North the visit
also buys. `tet test`
plays its `actions` instead, and checks `expectations.json`.
