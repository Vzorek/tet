# Card trucks

Trucks are guest classes on NFC cards that boxes host; a box runs a truck's events
against the state on its card and journals them as its own
([guests](../../../docs/cards.md)). An office is the root's class; its laptop's "shift"
button pushes a timeline event, which each truck applies at its next visit. The box owns the
visit: it counts its trucks and notes their cargo, and counts them leaving when its reader
empties, noting the cargo they leave with. A truck's inspection reads the cargo its box noted
last.
Wares change hands within a visit, each trade whole: a truck's "buy" takes a ware from its
box, and a box takes up to two wares from each truck that docks with any (`moveUpTo`, fitted
to what the truck has).

`card-trucks` runs under a full root in the default mode (`corrections: "pausedCorrectionsOnly"`):
each box sends the root a `V` record per visit, and the root keeps every card's views.
[`card-trucks-partial`](../card-trucks-partial/game.ts) is the same game under a partial
root, where an unload sends the office a `delivered` request through the box's outbox, and
a box that has served sends a `docked` request from its `onEnter`, and a truck may buy; it
uses this directory's
device adapters.

`scenario.json` and `players.ts` play it on the simulator ([cards](../../../docs/cards.md#in-the-simulator)): two
truckers drive their trucks between the boxes North and South, load and buy at North, and unload at South. `tet test`
plays its `actions` instead, and checks `expectations.json`.
