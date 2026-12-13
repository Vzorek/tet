# Routing game

The routing game, its trucks [guests](../../../docs/cards.md) on NTAG213
cards, played in the default mode: a Destination's completion raises the game's `won`, which every router
shows.

Routers run on `generic` devices or on the routing-system box (`rg_box`, [RG box](../../../docs/screens.md)).

`scenario.json` and `players.ts` play a quicker short chain than `setup.ts` on the simulator ([cards](../../../docs/cards.md#in-the-simulator)):
Ann drives the blue truck between A and B, Ben the red one between B and C, until C, the sink, wins. Its routers
`tick` each second (`tickMs`). `tet test` cannot build this folder on its own, as its `rg_box` adapters import the box's screen from `devices/`; `ts/test/card-games-simulated.test.ts` plays its `actions` as `tet test` does, and checks `expectations.json`.
