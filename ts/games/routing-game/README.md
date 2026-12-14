# Routing game

The routing game, its trucks [guests](../../../docs/cards.md) on NTAG213,
215 or 216 cards, played in the default mode: a Destination's completion raises the game's `won`, which every router
shows. The round lasts `round` seconds, 900 in the current round; then the game's [schedule](../../../docs/rules.md#schedule)
pauses it.

Routers run on `generic` devices or on the routing-system box (`rg_box`, [RG box](../../../docs/screens.md)).

`scenario.json` and `players.ts` play a quicker short chain than `setup.ts` on the simulator ([cards](../../../docs/cards.md#in-the-simulator)):
Its routers' rows give `router` and `links` as numbers, as the setup tool would write them, since the
simulator takes no setup file; its values give the list of `routers`. Ann drives the blue truck between A and B, Ben the red one between B and C, until C, the sink, wins; its 30 s round
then ends, and every router shows the win, paused. Its routers
`tick` each second (`tickMs`). Its `rg_box` adapters set the box's screen and play its sounds through the box's render API ([RG box](../../../docs/screens.md#the-rg-box)). `ts/test/card-games-simulated.test.ts` also plays its `actions` as `tet test` does, and checks `expectations.json`.

## Mapping

The rules are in [RULES.md](RULES.md). `game.ts` maps them so:

| Rules | Here |
| --- | --- |
| Source, Factory, Destination | The classes `source`, `factory` and `sink`; a router's setup row names its class. A router's letter is its persistent name (`setup.fromIdentifier("letter")`) |
| Routers, and links both ways, fixed for the round | The setup's `routers`, a list of names, and `network`, a [graph](../../../docs/setups.md#graphs) of them given as pairs (`["A-B", "B-C"]`). The setup tool writes each router's place in `routers` (`id`) and its `links`, a bit per linked router, into its row; a truck's visit tests the bit of its last router (`notInBits`) |
| One process: inputs, output, duration | By class: `out` and `outAmount`; `in1`, `in2` (or `none`) and their amounts; the sink's `in1`–`in3`. `duration` in ms |
| Storage, its capacity shown | `stock1`–`stock3` and `stockOut`; `capacity`, only shown |
| Each second, start; finish after the duration | Event `start`, which the adapter's `tick` makes, starts the timer `finish` |
| Truck: one colour, a load, crashed | Guest class `truck` on a card: `colour` from the card's colour, `load`, `intact` |
| A visit, steps 2–6 | The truck's `onEnter` for each router class: a hop over no link crashes it (a transaction of `intact` into the router's `crashes`); a tap again at the same router pays no duty; any other arrival pays `duty` (`subtractClamped`). Then the cargo by its colour: unload, or load, as much as fits: one transaction whose router answers the least of what there is and the room, which the truck writes and the router gives (`least`) |
| Record, step 7 | `visits`, a [log](../../../docs/state.md#log) of the last eight visits on the card: `where` (the router's `id`), `when` (the game second), `load` (on arrival) and `duty` (the duty charged, 0 on a tap again). 28 bits a record, 28 B in all |
| Win, shown by every router | The sink's `finish` raises the game's `won`, which every router's adapter shows |
| Round time; outside it, visits refused; lost when time runs out | The schedule's prepared pause at `gameTime(game.params.round)`: every router takes it by its own clock, also one out of the root's reach, and a paused run refuses every visit. While the round runs, a router shows the time left (`game.left`); once the game time reaches `round`, it shows `WON` or, without a win, `LOST` (the box: `Lost`) |

Every number of the rules is a setup parameter (`setup.number`): durations, amounts, storage capacity, the game's
`duty` and its `round`; the links are the setup's `network`. Nothing changes during a round. The truck capacity is the declared max of `load`, 6, fixed when the game
is built.

Where the port departs from the rules:

- **The organizer may start the game again** after the round's pause; visits are then accepted again, and routers go
  on showing the round's end.
- **The visit record keeps the load on arrival, not the amount moved,** and the duty charged, not the duty paid. A
  visit's actions read the state before it, so the record cannot see what its own transaction moved. Both follow from
  the records: the duty paid is the smaller of `duty` and `load`, and the amount moved is the next record's `load`
  less this one's after the duty paid (for the last record, the truck's `load` now). Only the last eight visits are
  kept.
- **Only a 3-router setup.** `setup.ts` is a short chain of three routers, not the current round's sixteen; a
  setup of those would list `A`–`P` and their 32 links.
