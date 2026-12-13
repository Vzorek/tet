# Snake

Classic snake on one RoboticsBrno [Logic board](../../../docs/devices.md#logic-v20-and-logic-v21), v2.0 or v2.1. The board
is the root and the only device in the game.

## Rules

- The field is the 10×10. The snake starts `startLength` (3) cells long in row 4, its head at column 4, heading right.
- It takes one step a second.
- A press of an arrow of either cross (`left_up_pressed`, ...) sets its next move. An arrow back into the snake, against the way of its last step, is
  refused. Of several arrows within one second, the last one counts.
- Eating the food grows the snake by one and scores a point. The next food appears on a random free cell.
- Walls end the round; the snake doesn't wrap around. Running into itself also ends it; the cell its tail leaves in the
  same step is free. A full board (no free cell left) ends the round too.
- A press of either middle button (`left_enter_pressed`, `right_enter_pressed`) starts a new round once none is on.
  The best score is kept across rounds.
- While the organizer pauses the game, the snake stands still.

The 10×10 shows a green play sign before the first round. During a round it shows the snake in green, its head brighter,
and the food in red. When the round is over, the snake stays where it died, in orange-red, until the next round.

The 5 LEDs on top count the score in fives. Each LED is a point. The first five are green, the next five yellow, then
orange, violet, cyan, white. A full strip in one colour is a multiple of five. The strip turns blue while the organizer
pauses the game. It never shows red, which is how the firmware shows a [hard error](../../../docs/troubleshooting.md).

`startLength` (1–5) is a `runtime` param: the organizer can change it on the admin page while the game runs, and it
applies from the next round. The speed is the step's second, which is fixed (below).

## Where the logic lives

**All of it is in the game's rules (`game.ts`, `snake.ts`), on the game's `local` state.** The screen only draws that
state. The snake lives in the game code, its body and its next move in local state, one step
a second.

The state (`game.state.local`):

| Field | What |
| --- | --- |
| `body` | `ring(100, { min: 0, max: 99 })`: the snake's cells, `y * 10 + x`, tail first, head last (`last()`) |
| `heading` | the way of the last step, `oneOf(["up", "right", "down", "left"])`: 0 up, 1 right, 2 down, 3 left to snake.ts |
| `next` | the way of the next step, as the arrows set it |
| `food` | the food's cell |
| `draw` | the round's last random number, from which the next food is placed |
| `playing`, `rounds`, `score`, `best` | whether a round is on, how many there were, its points, the best of them |

The rules:

- **`start`** (a middle button): `game.input("start", { roll: random.u32(...) })`, a `run()` callback that makes a new
  snake and places the first food from `roll`. Only when no round is on.
- **`up`, `right`, `down`, `left`** (the arrows): plain actions, `next.set(way)`, with a precondition that a round is
  on and that `heading` is not the opposite way. So a reverse is refused by the rule, not by the screen.
- **The step**: `game.every(seconds(1), ...)`, the game's tick, which the root runs while the game is not paused, with
  the precondition that a round is on. A `run()` callback (`snake.ts`, `step`). It takes `next` as the new `heading`,
  computes the new head from `body.last()`, and ends the round at a wall or on the body (but not on the cell the tail
  leaves). On the food it appends the head, adds a point and places a new food; else it drops the tail and appends the
  head. A second is the speed chosen; an `every` can be as short as 100 ms.
- **The food** (`snake.ts`, `place`): A random number below the count of free cells (`100 -
  body.size()`); then the cells from the top left, skipping those in `body`, one less for each free one, until it is
  zero there. No free cell ends the round.

Why `run()` for `start` and `step`: rule actions can't do a step. A list has `append`, `pop` (the newest) and `clear`,
and `at()` takes only a literal index, so the tail can't be dropped; an amount is a field, a number, a param or an
input, never `head + 1`, so the new head can't be computed; and there is no loop for the food. A `run()` callback is
the DSL's way for this: it runs on the root as part of the event, and a replay computes the same. The cost is that the
build's checker can't verify it (`GAME1019`), and treats both events as changing anything they name.

**The randomness.** `start`'s `roll` is a Tet draw, the same wherever the event is replayed. The tick's rule can't
hand a draw to its callback (below), so each food after the first takes the next number of a small generator from
`draw`, which is local state (`snake.ts`, `advance`). A replay computes the same foods; there is one real draw a round.

**What the screens do.** `game-logic.ts`, the adapter of the family `logic` (both boards), reads `body`, `food`, `playing`, `rounds` and `score` and draws them
(`picture.ts`); its buttons only make the events. `render` runs when the state changes and once a second, as on every
device, which is enough for one step a second. The generic adapter (`game-generic.ts`) shows the 10×10 as text (`@`
head, `o` body, `*` food, `x` the snake once over) and a line with the state: `playing score 1 best 0 body 44,54,55,56
food 52`. Its buttons are `up`, `right`, `down`, `left` and `enter`.

**A Logic board restarting mid-round** loses nothing: every step is in its journal, and it replays them.

### The cost: one journaled event a second

Each step is an event of the root, written to the journal (docs/storage.md). A step's `E` record is 10 bytes
(`partial/root_records.hpp`: kind, time, code, read count, timeline count, flags), 13 with Chronicler's length and CRC.
The root also writes a snapshot of its state every 256 records, about 120 bytes. So a round costs about 13.5 bytes a
second, some 3,600 records and 48 KB an hour; an arrow press adds a record too.

The Logic board's journal is 576 KB, and with a partial root it keeps every record of the session. So **a session holds
about 11–12 hours of play**, then the game stops with `StorageFull`, and the organizer has to start a new session.
Steps happen only while a round is on and the game isn't paused. A restart replays at most the 256 records since the
last snapshot, so it stays quick.

## What Tet lacked

Each item is what a designer would need, found while building this game.

1. **A list can't drop its oldest element.** A ring has `append`, `pop` (the newest) and `clear`, in actions and in
   callbacks. A snake (a queue) has to drop its tail, so `step` copies the body, clears it and appends all but the
   tail, up to 100 cells a step. Smallest addition: `shift()` on a ring, dropping the oldest.
2. **Rule actions can't compute a cell or loop.** An amount is never `head + 1`, `at()` takes only a literal index, and
   there is no loop over cells, so the step and the food walk are JavaScript (`run()`), which the checker can't verify
   (`GAME1019`). Smallest additions for the food alone: a bounded loop over a range in actions, or a helper such as
   `random.free(<list>, <cells>)` that draws one of the cells not in a list. A declarative step would also need amounts
   computed from a list element (`body.last()` plus a field) and tests on them.
3. **A tick's rule can't give its callback a random draw.** `random.capture` in a rule is invisible to its `run()`
   (`device-class.ts` skips `run` when it looks for the rule's draws, and a tick's callback types have no `inputs`), and
   a tick takes no input. So only `start` draws, and the step's foods come from a generator in local state. Smallest
   addition: let a rule's `run()` read the rule's `random.capture` as `inputs`, as an input's draws are.
4. **`tet` projects can't import `devices/logic/screen.js`.** A project only reads its own `.ts` and `.json` files, and
   the `tet` package doesn't ship the helper. `picture.ts` keeps its colours as the strip's `rrggbb` text and joins them
   itself.
5. **Studio can't preview a Logic board.** It shows a device's `render` as text. A scenario device can set
   `"deviceType": "logic-v2.0"`, and then the simulator runs the real Logic adapter in mQuickJS. But Studio shows the JSON,
   not the LEDs.
6. **Setup values exclude runtime params.** setups.md says a setup's `values` are "the values of `defineGame`'s
   `params`", but `tet build` refuses runtime ones (`GAME1024`). So a setup can't pick the start length. The docs or the
   build should say which.

## On a Logic board

From [Studio](../../../docs/tutorial.md#examples), with the board on USB:

1. **Put Tet on the board.** On the [flasher](../../../docs/flasher.md), choose Logic v2.0 or v2.1 and flash it. It
   needs no console: the admin page makes it the root in step 4.
2. **Open Snake**: **File → Open example → Snake**.
3. **Press Build, then File → Export package.** It downloads `snake.tet` and its setup, `snake-setup-1.json`.
4. **Install it.** On the [admin page](../../../docs/admin.md#prepare) in the browser, press the plug and choose the board.
   The page asks whether to make it the root: agree ([how](../../../docs/devices.md#one-of-them-is-the-root)). Under
   **Prepare**, the file icon, then `snake.tet`, then the arrow beside its name.
5. **Make it ready**: press Snake. Its setup has no values, so it needs no setup file; **Load a setup file**, under
   **More**, takes `snake-setup-1.json` all the same.
6. **Start**: ▶ on the admin page. The 10×10 shows the play sign. Press either middle button to play.

Without Studio, `tet build ts/games/snake` writes the same two files, `.tet/game.tet` and `.tet/setups/1.json`, and
`tet deploy ts/games/snake --port <port>` installs the game. With ESP-IDF, the board's folder (`devices/logic-v2.0` or
`devices/logic-v2.1`) builds and flashes with `idf.py` ([devices](../../../docs/devices.md#building)).

## Tests

- `tet test ts/games/snake` plays `scenario.json` on the simulator with the generic adapter: a reverse refused, two
  turns, a middle button refused during a round, two turns and a meal, two turns and a second meal, three turns into
  itself, a new round with a reverse refused, a pause that holds the snake, and a crash into the right wall. The steps
  come on the game's whole seconds. `expectations.json` checks which presses the rules took and the final screen,
  `over score 0 best 2 body 47,48,49 food 40`. The same
  scenario with `"deviceType": "logic-v2.0"` and the Logic button names takes the same presses and ends with the same
  snake on the LEDs.
- `ts/test/snake.test.ts` builds the game; runs `step` and `place` on a ring that behaves as Tet's (moving, eating and
  growing, entering the tail's cell, a crash into itself and into a wall, food only on free cells, a full board); plays
  the scenario and checks `body`, `food` and `score` at nine moments; and draws the LEDs from given states with the
  built Logic adapter (play sign, snake, head, food, score strip, the snake once over, blue while paused).
- Studio's `npm --prefix studio test` (`studio/test/examples.test.mjs`) builds the Snake example as Studio does and as
  `tet build ts/games/snake` does, and checks that the package and the setup are the same. `npm --prefix studio run
  test:examples` opens it in Studio from File → Open example, builds it, and checks the two exported files against them.
- Played on a Logic v2.0 board; the firmware of both versions builds.
