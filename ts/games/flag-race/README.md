# Flag race

The example game of [games with a partial root](../../../docs/rules.md), a
partial-root package (of the format version). Two to eight teams, named by the setup's `teamNames`
and picked per device by its `team` key. A
`player` picks up the flag (`carrying`, a neighborhood field its neighbours see); a score
made next to a carrier adds a point to its team's entry of `teams`, a `keyed` value of the game. Once its
team has 10 points a player's `claim` sends the request `claim`; the root
applies the first one to arrive while the race is `open`, closes it and pushes a timeline event `won`
(`once`, proven by `open`), and every player's reaction records the winner. The organizer's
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
the team, below it a flag while carrying, then the whole panel the winner's colour. These two draw with `logic-screen.ts` and
`robodeck-screen.ts`, copies of the boards' screen helpers from `devices/logic/` and `devices/robodeck/`
([screens](../../../docs/screens.md#the-logic-boards)), so that `tet test` and `tet studio` open this folder on its own.

`scenario.json` plays setup 1's teams: A, a Logic board, picks up the flag; B, beside it, scores 10 times and claims, and
the foxes win; then the organizer awards the owls. `expectations.json` checks the end. C, an owl, is a `generic` device:
in the simulator a `robodeck` device fails as it loads, with `InternalError: out of memory` (not yet fixed), so the scenario
does not play the RoboDeck adapter.

`test/flag-race.test.ts` checks the build; `flag_race_schwi_tests` plays it over Schwi
(`scenarios`, six devices; `congestion`, twenty). Results are in the spec's
[rules](../../../docs/rules.md).
