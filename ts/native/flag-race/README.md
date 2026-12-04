# Flag race

The example game of [mini-root games](../../../docs/mini-root-games.md#1-authoring-api), a
mini package (execution ABI 2). Two teams, set per board by the setup's `team` key. A
`player` picks up the flag (`carrying`, a neighborhood field its neighbours see); a score
made next to a carrier adds a point to its team in `points`, a KeyedCounter LVar. Once its
team has 10 points a player's `claim` sends the request `claim`; the root's `referee`
applies the first one to arrive while the race is `open`, closes it and notifies `won`
(`once`, proven by `open`), and every player's reaction records the winner. The operator's
`award` button is a root event: it gives a team 5 points and notifies `bonus` with its
number, which every player counts; it works while paused too.

Adapters: `generic` for host tests (`pick`, `score`, `claim`; `award-red`, `award-blue` on
the root), and `c3-console` for the bench console's two buttons: on a player `tap` scores
and `light` picks up the flag, then claims once carrying it; on the root `tap` awards red
and `light` blue. Console output is JSON.

`test/flag-race.test.ts` checks the build; `flag_race_schwi_tests` plays it over Schwi
(`scenarios`, six boards; `congestion`, twenty). Results are in the spec's
[step 9](../../../docs/mini-root-games.md#8-implementation-steps).
