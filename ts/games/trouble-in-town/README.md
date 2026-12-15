# Trouble in Town

Teams complete tasks at stations around a town, under the eye of its government. Each task adds to the team's score,
shown on the board in the square; noisy tasks raise the town's alarm, which every station shows, and disabling a
surveillance station lowers it. The organisers send disasters and weather events, which stop production in a district
of the town for a while. The tasks themselves are not part of the game: a task is a button at a station.

It plays with a full root (`root: "full"`), as the alarm needs one. Every class plays on `generic` devices.

`tet test` plays `scenario.json` and checks `expectations.json`: a station leaves the town's reach during a disaster
in its district, which the organisers end early with `end 1` on the root's console, and comes back after it; a second
begin there meanwhile is refused; a disaster in the north ends by itself. The scores, the alarm and the supplies come out as the rules say.
`ts/test/trouble-in-town.test.ts` plays it too, and checks what the stations showed on the way: the station back in
reach drops what it produced during the disaster, and the board counts its task made out of reach once it hears it.

## Mapping

The rules are in [RULES.md](RULES.md), the guesses in [Open](RULES.md#open). `game.ts` maps them so:

| Rules | Here |
| --- | --- |
| A team's score, which only grows, adds up also out of reach, each task once | The game's `teams`, a `keyed({ points: Sum() }, teamNames)` ([entries](../../../docs/state.md#entries)), where `teamNames` is `setup.names({ min: 2, max: 16 })`: the setup names the teams. Only the stations' rules add to it and nothing tests or reads its number in a rule, so the build keeps it as an LVar, a slot for each team, as it would a plain `Sum`: a station adds to its own part, which it sends whether or not anyone hears, and the parts merge exactly, in any order ([how a value is kept](../../../docs/state.md#how-a-value-is-kept)) |
| A task at a station, for one team | A station's event `task`, from its button, adds 1 to `teams.get(station.params.team)`: the mock sets each station up for one team (`team`, a `setup.key(teamNames)`) |
| The board in the square | The root's device: the game's adapter shows `alarm` and each team that scored, by the name the setup gives it (`game.state.global.teams.entries()`). The root is the town's one fixed device, so a class of its own for the board is not needed |
| One alarm, raised by noisy tasks, never below zero, any station changes and reads it | The game's `alarm`, a `Bounded({ min: 0, max: 1000 })`. A task adds the station's `noise` (a setup value; 0 is a quiet station). A `Bounded` stops at its bounds at each change, so the order of changes matters: it is a shared value, which the full root keeps in order, and a device out of reach of the root shows the last result plus the changes it has heard of since ([who decides](../../../docs/state.md#who-decides)) |
| Disabling a surveillance station lowers the alarm, without effect at zero | The class `surveillance`; its `disable` subtracts 1 from `alarm`, which stops at 0. No condition tests the alarm: a disabling at zero is not refused, it changes nothing, as the rules say |
| Ambiguous alarm changes | Ordered by the root by the time they were made: a disabling made at zero counts after all if a noisy task made earlier, out of reach, raised the alarm first. No conflict is listed, as no rule has a condition on the alarm |
| Disasters and weather, triggered only by the organisers | The [lasting timeline event](../../../docs/sessions.md#lasting-events) `disaster`, with a `district`, which only the root sends: from the organisers' buttons `beginNorth` and `beginSouth` on the root's device. A timeline event reaches every device, also one that was away ([the game](../../../docs/rules.md#the-game)) |
| An event lasts a while; two do not overlap in a district | `disaster` lasts its `length`, which each button gives from the setup's `disasterLength` (seconds); `lasts: seconds(30)` is only its default. Every device ends it by its own clock, also one out of reach. A begin is refused while one is on in the district (`disaster.inactive({ district })`, which the root reads from its timeline). The organisers end one sooner, or make it longer, with `end <n>` on the root's console or the admin page |
| Which stations an event affects; which conditions are on, also for a station that missed them | A station's `district` (setup value); `struck` is 1 from a `disaster.start` of its district to its `disaster.end`. The timeline holds every entry, so a station back in reach learns all it missed, in order |
| Production stops during an event, and what a station made during one it missed is discarded | A station's tick `every(seconds(10))` adds to its `supplies` only while `struck` is 0. `disaster` is `late: "atItsTime"` ([late entries](../../../docs/sessions.md#late-entries)): a station that hears of it, or of a change of its end, late plays its records again with its start and its end each at its time, so its ticks during the event no longer apply and are dropped |
| Every station shows the alarm | Each class's adapter shows `alarm`; a station also its `supplies` and `disaster` or `clear` |

The organisers may also send events by the clock, without pressing: a `send` step of the game's
[schedule](../../../docs/rules.md#schedule), `{ send: disaster.send({ district: 1 }), at: gameTime(600), prepared: true }`,
which every station applies at its time by its own clock, also out of reach. The game has none, as the description
gives no times.

## What the language does not say

- **A score added during an event stays.** Only what a station did alone is placed again: a change of a value of the
  game involves others, as the device sends it at once, so a task completed during an event a station missed counts
  ([late entries](../../../docs/sessions.md#late-entries)). The game therefore lets tasks count during events, and only
  production stops. A rule that refused tasks during an event would not undo those made by a station out of reach.
- **An event's length is a setup value.** The buttons send the setup's `disasterLength`, so every event lasts as long,
  unless the organisers end it sooner or make it longer on the console. An organiser's input that gives the length is
  no part of the language yet.
- **The organisers end an event on the console, not with a button.** A rule of the game cannot change an event's end:
  only the organizer's `end <n>` does, naming the event by its number in the timeline (`timeline` lists it).
- **No branching on an organiser's input.** An organiser's input is no subject of `guards()` or `match()`, so each
  district has its own button and rule. More districts means more of each.
- **The timeline bounds the events.** About 135 events fit in a session's timeline (`GAME1015`), less each end the
  organisers change: enough for a game, but a limit the organisers should know.
- **Ambiguous alarm changes are settled without a word.** The root orders them by time and the alarm stops at 0 at
  each; a disabling that players saw do nothing may count later. No conflict tells them, as no rule tests the alarm,
  and a test would only list it for the organisers.
