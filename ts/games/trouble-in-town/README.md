# Trouble in Town

Teams complete tasks at stations around a town, under the eye of its government. Each task adds to the team's score,
shown on the board in the square; noisy tasks raise the town's alarm, which every station shows, and disabling a
surveillance station lowers it. The organisers send disasters and weather events, which stop production in a district
of the town for a while. The tasks themselves are not part of the game: a task is a button at a station.

It plays with a full root (`root: "full"`), as the alarm needs one. Every class plays on `generic` devices.

`tet test` plays `scenario.json` and checks `expectations.json`: a station leaves the town's reach during a disaster
in its district and comes back after it, and the scores, the alarm and the supplies come out as the rules say.
`ts/test/trouble-in-town.test.ts` plays it too, and checks what the stations showed on the way: the station back in
reach drops what it produced during the disaster, and the board counts its task made out of reach once it hears it.

## Mapping

The rules are in [RULES.md](RULES.md), the guesses in [Open](RULES.md#open). `game.ts` maps them so:

| Rules | Here |
| --- | --- |
| A team's score, which only grows, adds up also out of reach, each task once | The game's `red` and `blue`, each a `Sum` ([values of the game](../../../docs/state.md#values-of-the-game)). Only the stations' rules add to them and nothing tests or reads their number in a rule, so the build keeps them as LVars: a station adds to its own part, which it sends whether or not anyone hears, and the parts merge exactly, in any order ([how a value is kept](../../../docs/state.md#how-a-value-is-kept)) |
| A task at a station, for one team | A station's events `redTask` and `blueTask`, from its buttons |
| The board in the square | The root's device: the game's adapter shows `red`, `blue` and `alarm`. The root is the town's one fixed device, so a class of its own for the board is not needed |
| One alarm, raised by noisy tasks, never below zero, any station changes and reads it | The game's `alarm`, a `Bounded({ min: 0, max: 1000 })`. A task adds the station's `noise` (a setup value; 0 is a quiet station). A `Bounded` stops at its bounds at each change, so the order of changes matters: it is a shared value, which the full root keeps in order, and a device out of reach of the root shows the last result plus the changes it has heard of since ([who decides](../../../docs/state.md#who-decides)) |
| Disabling a surveillance station lowers the alarm, without effect at zero | The class `surveillance`; its `disable` subtracts 1 from `alarm`, which stops at 0. No condition tests the alarm: a disabling at zero is not refused, it changes nothing, as the rules say |
| Ambiguous alarm changes | Ordered by the root by the time they were made: a disabling made at zero counts after all if a noisy task made earlier, out of reach, raised the alarm first. No conflict is listed, as no rule has a condition on the alarm |
| Disasters and weather, triggered only by the organisers | The timeline event `disaster`, with a `district` and `on` (1 begins, 0 ends), which only the root sends: from the organisers' buttons `disasterNorth` and `disasterSouth` on the root's device. A timeline event reaches every device, also one that was away ([the game](../../../docs/rules.md#the-game)) |
| An event lasts a while | Each button starts a timer of the game, `northCalms` or `southCalms`, of the game's setup value `disasterLength` (ms); when it runs out the root sends the end. Pressed again while on, the timer starts anew |
| Which stations an event affects; which conditions are on, also for a station that missed them | A station's `district` (setup value); it keeps whether its district is struck in `struck`, set by each `disaster` of its district. The timeline holds every entry, so a station back in reach learns all it missed, in order |
| Production stops during an event, and what a station made during one it missed is discarded | A station's tick `every(seconds(10))` adds to its `supplies` only while `struck` is 0. The event is `late: "atItsTime"` ([late entries](../../../docs/sessions.md#late-entries)): a station that hears of it late plays its records again with the event at its time, so its ticks in the event no longer apply and are dropped |
| Every station shows the alarm | Each class's adapter shows `alarm`; a station also its `supplies` and `disaster` or `clear` |

The organisers may also send events by the clock, without pressing: a `send` step of the game's
[schedule](../../../docs/rules.md#schedule), `{ send: disaster.send({ district: 1, on: 1 }), at: gameTime(600) }` and its end
`after(...)`. The game has none, as the description gives no times.

## What the language does not say

- **A score added during an event stays.** Only what a station did alone is placed again: a change of a value of the
  game involves others, as the device sends it at once, so a task completed during an event a station missed counts
  ([late entries](../../../docs/sessions.md#late-entries)). The game therefore lets tasks count during events, and only
  production stops. A rule that refused tasks during an event would not undo those made by a station out of reach.
- **An event's length is the game's, not the event's.** A timer's delay is a constant or a setup value, not a value an
  event carries, so each event cannot say how long it lasts. The root ends each event with a second timeline event,
  which costs the timeline 9 bytes more.
- **One timer per district.** A rule cannot pick a timer by a value, and an organiser's input is no subject of
  `guards()` or `match()`, so each district has its own button, timer and two rules. More districts means more of each.
- **Overlapping events in a district are one.** The root has one timer per district, so a second begin there restarts
  it and one end clears the district. Events of their own, each with its end, would need a timer for each.
- **The timeline bounds the events.** About 150 begins and ends fit in a session's timeline (`GAME1015`): enough for a
  game, but a limit the organisers should know.
