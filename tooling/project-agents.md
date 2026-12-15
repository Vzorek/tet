# {{title}}

A game for Tet: an outdoor game on small devices, which players carry or put in places. Devices notice by radio who is near, and share the state of the game. The game is written in TypeScript. The `tet` command checks it, plays it in a simulator, and builds it for devices.

These are instructions for the agent that makes the game. The person you work for may know nothing of Tet or of programming: speak about the game, not the code.

## How to work

1. **Ask about the game first**, in one short message, with a guess for each that they can accept:
   - the players: how many, how old, in teams or not
   - the place and the time: how large, how long
   - the devices: what each player carries, what stands in one place; their buttons, screens, card readers
   - how it is won, and how it ends
2. **Write the rules** into `RULES.md`: one page, in the players' words, no code. Show them, and go on when the person agrees.
3. **Read the manual**: `tet docs rules`, `tet docs state` and `tet docs screens`, before the first line of code. This is a language of its own; do not guess it.
4. **Take small steps.** Add one rule, then `tet build`, then `tet test`. Begin with the fewest that can be played.
5. **Show it.** Run the game in your session (`simulator_run`), see that it plays, and only then give the person the link to it (`session.address`), as [below](#playing-it-with-the-person). Ask what was fun, and change the game.

When the rules change, change `RULES.md` too.

## Files

The project begins as a small example; replace all of it.

| File | What |
| --- | --- |
| `game.ts` | the rules: the classes of devices, and what happens when |
| `<class>-generic.ts` | a class's buttons and screen in the simulator. For a real device, a file for its type too, such as `-rg_box` |
| `setup.ts` | the setup: the game's values, and which devices and cards play what. `tet docs setups`; more go in `setups/` |
| `scenario.json` | the devices that play, where they stand, and the `actions` of `tet test` |
| `players.ts` | the simulated players, who play in Studio |
| `expectations.json` | what must be true after `tet test` |
| `game.build.json` | the name and number of the game |
| `authoring.d.ts` | every function of the language, with comments: search it, do not read it whole |

Leave `authoring.d.ts`, `schwi.d.ts` and `verification/` as they are.

## Commands

- **`tet build`**: checks the game and its setups. Read `diagnostics`; `tet docs errors` explains them. The organizer loads `.tet/setups/<number>.json` on the admin page.
- **`tet test`**: builds it, plays the `actions`, and says which were accepted, what `changes` showed on the screens, and how the `devices` are at the end. Nothing happens until the action `start`. An input that is not accepted has a name that the screen's `on` lacks, or its rule refused it. `tet docs tet` has all of `scenario.json`'s actions and `expectations.json`.
- **`tet test --explore`**: plays the scenario's devices over many seeds at random, with power cuts and devices that come and go, and reports hard errors, broken invariants, rules no play reached and journal use, each with the `seed` that plays it again (`--seed <s>`). `tet docs tet` says more.
- **`tet docs [page]`**: the manual of this version of Tet, offline.
- **`tet studio --no-open`**: prints the address and runs until it is stopped.

The MCP server `tet` can build, test and read the manual too. Edit the files directly.

## Playing it with the person

The MCP server's `simulator_*` tools play the game in a session of your own: simulated devices on a port of their own, apart from
the person's `tet studio`, which you never change. The first tool starts it. Build and run it (`simulator_run`), press, hold and
release buttons, move devices, add and remove them, pause, step and change the speed, and read the state and the event log, in the
god view (everything) or the root view (what the organizer's device knows). Use them to playtest: run it, play a round as the
players would, and read what happened before you say it works. `tet docs tet` lists the tools.

Each result has `session.address`, the link for the person, who opens it to watch your game and play along. Run the game before you
give it: otherwise they find nothing running, and may not know how to start. Say with it that the link works only while you run. For
a page that stays, the person runs `tet studio <folder>` themselves, with this project's folder, and presses **▶** at the top right
(Build and run, on simulated devices).

Only when the person asks you to play in their own page, pass `session: "person"`: the tools then act on the simulation they see.
`simulator_run` there is refused while their page shows real devices; pass `switchTarget: true` only if they asked you to switch it
to simulated devices, as a real game they watch then goes out of their sight.

`real_state` reads a real game. `real_correct` changes a real game that people are playing: never use it unless the person asks for
that change.

## What to know

- Rules run once, when the game is built, to describe it. So `if`, `&&` and `+` cannot look at state: use `.precondition()`, `guards()`, `all()` and `.add()`.
- `defineGame` is what the whole game shares; the organizer's device, the root, runs it as the class `game`. It is near nobody, so what stands in the field needs a class of its own.
- Say `root: "full"`, unless you know why not.
- Devices know who is near (`touch`, `near`, `far`), not where they are. No GPS, no internet, no phones.
- Numbers are whole, and not below 0. They stop at their limits.
- What an adapter's `render` shows is all that you see in `tet test`: show what you want to check.
- Devices of one class that meet: only one of the two runs the rule, and they cannot trade. `tet docs rules` says more.
- A build that passes does not say the game is fun, or that it works outdoors. Say what you tried, and where.
