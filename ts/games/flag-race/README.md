# Flag race

An example game with a partial root (`root: "partial"`), of the format version: its values of the game are
[merged](../../../docs/state.md#who-decides), and its win is [asked](../../../docs/state.md#who-decides) of the root by a
request. Two to eight teams, named by the setup's `teamNames`
and picked per device by its `team` key. A
`player` picks up the flag (`carrying`, a neighborhood field its neighbours see); a score
made while a carrier is anywhere in reach (`player.far`, [devices near each other](../../../docs/rules.md#classtouch-classnear-classfar)),
the scorer itself not counted, adds a point to its team's entry of `teams`, a `keyed` value of the game. Once its
team has 10 points a player's `claim` sends the request `claim`; the root
applies the first one to arrive while the race is `open`, closes it and pushes a timeline event `won`
(`once`, proven by `open`), and every player's reaction records the winner (`winner`, `oneOf(teamNames)`). The organizer's
`award` button is a root event: it gives a team 5 points and pushes a timeline event `bonus` with its
number, which every player counts; it works while paused too.

Device adapters: `generic` for host tests (`pick`, `score`, `claim`; `award-red`, `award-blue` on
the root), and `semaphore` for the bench console's two buttons: on a player `tap` scores
and `light` picks up the flag, then claims once carrying it; on the root `tap` awards red
and `light` blue. Console output is JSON. A player also has a `logic` adapter, for both Logic boards: a
press of the left cross's middle button (`left_enter_pressed`) picks up and claims, of the
right one's (`right_enter_pressed`) scores; the top strip
shows the team, the 10×10 a flag while carrying, then the winner's colour. And a `robodeck`
adapter: BOOT picks up and claims, a press of the D-pad's up (`up_pressed`) scores; a bar on top of the 64×64 panel shows
the team, below it a flag while carrying, then the whole panel the winner's colour. Both have a colour for each of the eight
teams a setup may name, the same on both. These two draw with `logic-screen.ts` and
`robodeck-screen.ts`, copies of the boards' screen helpers from `devices/logic/` and `devices/robodeck/`
([screens](../../../docs/screens.md#the-logic-boards)), so that `tet test` and `tet studio` open this folder on its own.

`scenario.json` plays setup 1's teams: A, a Logic board, picks up the flag; B, beside it, scores 10 times and claims, and
the foxes win; then the organizer awards the owls. C, an owl, is a RoboDeck, whose panel ends in the foxes' red.
`expectations.json` checks the end.

`ts/test/flag-race.test.ts` checks the build and the RoboDeck adapter's colours; `test/flag_race_schwi_tests.cpp`
plays it over Schwi (`scenarios`, six devices; `congestion`, twenty).
