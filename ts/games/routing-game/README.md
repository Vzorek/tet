# Routing game

The routing game, its trucks [guests](../../../docs/cards.md) on NTAG213
cards, played in the default mode: a Destination's completion raises the game's `won`, which every router
shows.

Routers run on `generic` devices or on the routing-system box (`rg_box`, [RG box](../../../docs/screens.md)).

`scenario.json` and `players.ts` play a quicker short chain than `setup.ts` on the simulator ([cards](../../../docs/cards.md#in-the-simulator)):
Ann drives the blue truck between A and B, Ben the red one between B and C, until C, the sink, wins. Its routers
`tick` each second (`tickMs`). `tet test` and `tet studio` open this folder on its own: its `rg_box` adapters draw with `rg-box-screen.ts`, a copy of the box's screen helper from `devices/rg_box/` ([RG box](../../../docs/screens.md#the-rg-box)). `ts/test/card-games-simulated.test.ts` also plays its `actions` as `tet test` does, and checks `expectations.json`.

## Mapping

The rules are in [RULES.md](RULES.md). `game.ts` maps them so:

| Rules | Here |
| --- | --- |
| Source, Factory, Destination | The classes `source`, `factory` and `sink`; a router's setup row names its class. A router's letter is its persistent name (`setup.fromIdentifier("letter")`) |
| Links, both ways | `links`, a bit per linked router, bit 0 for `A`, in both routers' setup rows |
| One process: inputs, output, duration | By class: `out` and `outAmount`; `in1`, `in2` (or `none`) and their amounts; the sink's `in1`–`in3`. `duration` in ms |
| Storage, its capacity shown | `stock1`–`stock3` and `stockOut`; `capacity`, only shown |
| Each second, start; finish after the duration | Event `start`, which the adapter's `tick` makes, starts the timer `finish` |
| Truck: one colour, a load, crashed | Guest class `truck` on a card: `colour` from the card's colour, `load`, `intact` |
| A visit, steps 2–7 | The truck's `onEnter` for each router class: a hop over no link crashes it (a transaction of `intact` into the router's `crashes`); a tap again at the same router pays no duty; any other arrival pays `duty` (`subtractClamped`). Then the cargo by its colour: unload the whole load, or load as much as fits (`moveUpTo`) |
| Win, shown by every router | The sink's `finish` raises the game's `won`, which every router's adapter shows |

Every number of the rules is a setup parameter (`setup.number`): durations, amounts, storage capacity, links and the
game's `duty`. Nothing changes during a round. The truck capacity is the declared max of `load`, 6, fixed when the game
is built.

Where the port departs from the rules:

- **No round time.** The round lasts as long as the organizer runs it; nothing is lost when a time runs out. A
  [schedule](../../../docs/rules.md#schedule) could give it its 900 s round, `{ do: "pause", at: gameTime(seconds(900)),
  prepared: true }`; the port does not have one yet.
- **The visit record keeps only router ids.** `visits` holds the last eight routers, not when, how much moved, or the
  duty paid.
- **Only a 3-router setup.** `setup.ts` is a short chain of three routers, not the current round's sixteen.
