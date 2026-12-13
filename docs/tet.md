# The `tet` command

`tet` makes, tests and installs games from a terminal. AI agents make games with it, and it opens [Studio](tutorial.md), where you see them.

```sh
tet init my-game
tet studio my-game
tet test my-game
tet deploy my-game --port /dev/ttyACM0
```

Without a folder, a command takes the current one.

## Install

With [Node.js](https://nodejs.org) 24 or newer:

```sh
npm install -g https://github.com/Vzorek/tet/releases/latest/download/tet.tgz
```

The same again installs a newer version. Installing needs the internet; `tet` itself does not. To build it yourself, see [development](development.md#the-tet-command).

## Commands

### `tet init <folder>`

Makes a project with the example game, in a new or empty folder. The game gets the name of the folder.

### `tet studio [folder]`

Opens [the app](app.md) on the project: Studio as its Editor, and the admin page as its Prepare and Play. Files are saved in the folder; **File → Reload from disk** takes what another editor has changed.

It serves the [admin page](admin.md) alone too, at the address it prints after `Admin:`, and runs the root that the organizer chooses there: the device at the USB, or this computer with that device as its gateway ([the root](admin.md#the-root)). The folder is the admin's workspace: what is prepared is in `.tet/admin/`, and so is the journal of a root on this computer.

- **`--no-open`**: prints the address instead of opening a browser.
- **`--listen <port>`**: at this port, and no other; 0 for any free one.
- **`--port <port>`**: the root's board or gateway is the device at this serial port, as `tet root --port` says.

Without `--listen`, each project has a port of its own, so that its address stays the same from one run to the next: the browser
keeps what the app remembers by the address (the target, the test sessions and **Don't ask again**, the game's setups, the
simulated root's workspace), and loses it at another. The first time it is one from 20000 to 29999, chosen by the folder's path; if
another program has it, the next free one. The port it listens at is kept in `.tet/studio-port` and taken again the next time
(`projectPort` and `keepPort` in `tooling/src/server.mjs`).

### `tet root [folder]`

The admin page and the root of `tet studio` without Studio, for a computer without a screen, such as a Raspberry Pi. It prints the page's address.

- **`--listen <port>`**: at this port; 8787 if not given.
- **`--address <ip>`**: at this address of the computer; `127.0.0.1` if not given. Anyone who reaches the page controls the root.
- **`--port <port>`**: the device at the USB, the root's board or this computer's gateway, is the one at this serial port, such as
  `/dev/ttyACM0`, and no other is looked for. Unsaid, it is the first of the USB serial ports that the system lists that answers;
  a port the system does not list, such as one that a program passes on from a board elsewhere, is found only so. A root with a
  game made ready is waited for at this port alone (`port` of `RootHost` in `tooling/src/admin.mjs`).

#### One `tet` a folder

One `tet studio` or `tet root` at a time serves a folder: two would share its root, its workspace and the journal of its root
on this computer. The one that serves it holds `.tet/admin/tet.lock`, which says which command it is, its process and its
address (`holdFolder` in `tooling/src/admin.mjs`), as the admin service holds its workspace with `workspace.lock`. A second
refuses to start and names the first: `tet studio (process 4242, at http://127.0.0.1:41234) uses this folder already`. It refuses
before it listens, so it neither takes another port nor changes the one kept in `.tet/studio-port`. The lock
goes when the first stops; one left by a process that no longer runs is taken over.

### `tet build [folder]`

[Checks](errors.md) the game and its [setups](setups.md), and writes `.tet/game.tet`, the file to [install](admin.md#prepare), and each setup to `.tet/setups/<number>.json`, for the admin page. Only Studio checks that the game fits in a device's memory.

### `tet bundle [folder]`

Builds the game as `tet build` does, and writes `.tet/game.tet-bundle` too: the game and its setups in one file, a
[bundle](setups.md#bundles), to open in the app or on the admin page. Where it opens, the first setup is made ready.

- **`--game-only`**: the game alone, without its setups.

### `tet test [folder]`

Builds the game, plays the `actions` of `scenario.json`, and checks `expectations.json`. The simulated players do not play, and the game is paused until an action starts it:

```json
"actions": [
  { "time": 3000, "type": "command", "name": "start" },
  { "time": 4500, "type": "input", "device": 1, "name": "chop" }
]
```

The time is in ms; `pause`, `create`, which makes a new session after a pause, and `move` with `x` and `y`, work too. A `start` or `pause` with `"in": <s>`, in seconds as on the console, is [scheduled](sessions.md#scheduled-starts-and-pauses) that long after the action on the session clock, and its result says its `entry`, its number in the timeline; `{ "type": "command", "name": "cancel", "entry": 3 }` cancels one, and `{ "type": "command", "name": "next" }` does the next prepared step of the [game's schedule](rules.md#schedule) now. A card is held to a station's reader and taken away again with `{ "type": "present", "card": "Truck 1", "device": 1, "input": "load" }` and `{ "type": "withdraw", "card": "Truck 1" }` ([cards](cards.md#in-the-simulator)); a visit is accepted once it is on the card. A device with `joinsAt` or `leavesAt` is switched on or off that many seconds after the first `start`, as in Studio ([`scenario.json`](tutorial.md#scenariojson)). It says which actions were accepted, what changed on the screens, who joined and left, and how the devices are at the end. All that happened, with the radio messages, is in `.tet/trace.json`.

- **`--trace`**, **`--no-trace`**: whether `.tet/trace.json` keeps the engine's trace, all that happened with the radio
  messages. Unsaid, it does for a scenario of at most two minutes and not for a longer one, which then says
  `"traced": false`; the rest of the result is in the file either way.

The engine keeps its trace in its own memory for as long as the play runs, and that memory ends at 1 GiB: a trace grows
by about 50 MB of `.tet/trace.json` a minute of a game of 18 devices, and filled it before 20 minutes (`std::bad_alloc`,
which says to play it `--no-trace`). Without it a test's memory does not grow with its duration: the screens are read at
most a thousand times, so a 20-minute scenario of that game takes the memory of a one-minute one, about 600 MB, and
seconds to play. The two minutes keep the trace of the short scenarios that tests usually are, at about 1 GB of memory
at most; a test that wants the trace of a longer one asks for it, within that 1 GiB. The trace stays the engine's JSON
text all the way to the file, which is not parsed and written again (`simulate` in `tooling/src/engine.mjs`,
`TRACE_LIMIT`; `trace` in a scenario as the engine reads it, `simulator/bindings.cpp`). `run_scenario` over MCP keeps no
trace, as its result has none.

A `scenario.json` or `expectations.json` that cannot be played or checked ends the test, as does an action the engine refuses, such as an input to a device that is off or carries no device (`"device": false`). The result says why in `error`, with what was played before, and so does `.tet/trace.json`. So does a build or a test that cannot run at all, such as one whose `game.build.json` is wrong or that takes longer than two minutes.

### `tet docs [<page>]`

Prints a page of this manual, such as `tet docs rules`, or the list of them.

### `tet devices`

Lists the serial ports; devices connected by USB are among them.

### `tet deploy [folder] --port <port>`

Builds the game and installs it on the root at this port, if no game runs there. Preparing and starting it is for the [admin page](admin.md).
A build that the root would not play, as it holds another build of the game of its revision or a newer one, takes the revision one
above the newest there, as **▶** does in [the app](app.md#build-and-run): `tet deploy` writes it to `game.build.json`, builds again,
and says it as `raised` in its result.

Given a [bundle](setups.md#bundles) in place of the folder, such as `tet deploy game.tet-bundle --port /dev/ttyACM0`, it installs the
bundle's game without building, of the revision it has. Its setups are for the admin page.

### `tet monitor --port <port>`

Prints what the device says.

### `tet mcp [folder]`

Serves the project to an AI agent. See [below](#ai-agents).

The result is JSON; with `--json`, on one line. A build or test that fails ends with a code other than 0.

## A project

- **`game.ts`**: the game, with other `.ts` files it imports.
- **`setup.ts`**, or files in **`setups/`**: [setups](setups.md), which the organizer loads on the admin page.
- **`players.ts`**, **`scenario.json`**: [simulated players](tutorial.md#more-about-the-simulator). `scenario.json` is needed.
- **`game.build.json`**: `{ "name": "campfire", "revision": 2 }`.
- **`AGENTS.md`**, **`CLAUDE.md`**, **`.mcp.json`**: what an [AI agent](#ai-agents) reads.
- **`expectations.json`**: what `tet test` checks. Delete or replace the one that `tet init` made for its example.

### `expectations.json`

```
[
  { "device": 1, "field": "status", "equals": "Loaded" },
  { "action": 1, "accepted": true }
]
```

- **`device`**, **`field`**, **`equals`**: how a device is at the end. Devices are counted from 0, as in the scenario. `field` is `shown`, what its screen shows; `status`, `Loaded` when it plays; `error`, `null` for none; `problem`, `""` for none; or `state`, its bytes in a list.
- **`action`**, **`accepted`**: whether the press of a button was taken. Actions are counted from 0, in order of time.

A device that ends with an error or a problem fails the test, unless an assertion is about it: one about the device's `error` expects its error, one about its `problem` its problem, and checks it as any assertion does (`expectedFaults` in `tooling/src/expectations.mjs`). An error or a problem no assertion is about still fails it.

## AI agents

Start the agent in the folder of the game. Its `AGENTS.md` tells it how to make a game; add your own wishes there. The agent edits the files and runs `tet`.

`.mcp.json` also gives it `tet` as an MCP server, with tools to read and write the project, build it, run the scenario and read this manual. For an agent that keeps its settings elsewhere, the command is `tet mcp <folder>`.

### Agents in the app

While `tet studio` runs for the project, with the app open, the MCP server's other tools reach the simulation the app shows, and
the root of `tet studio`, as the person sees them.

`tet studio` writes where it listens, and the app's access token, to `.tet/studio.json`, readable by its owner alone, and removes it
when it stops; `tet root` writes it without the token. It is the file of the `tet` that holds the folder
([one `tet` a folder](#one-tet-a-folder)): a second one that refuses to start neither writes it nor removes it. The MCP server reads it, and asks `tet studio` (`studioOf` in
`tooling/src/agent.mjs`):

- **The root**: as the admin page does, at `/api/root`.
- **The simulation**: at `/api/tet/agent`. The simulation runs in the app's page, so `tet studio` passes the request on to the page,
  which takes it from `/api/tet/agent/next`, waiting for one, and answers at `/api/tet/agent/answer` (`PageChannel`;
  `connectAgent` in `studio/src/agent.ts`). The page builds and runs as the hammer and **▶** do, and the rest is the simulator's
  `tetSimulator.agent` (`studio/simulator/agent.js`), which asks the simulated game as the simulator's own buttons do. If two pages
  are open, the first that asked takes every request, for as long as it stays open: each page names itself (`page` in what it sends
  to `/api/tet/agent/next`), and one that has not asked again for 3 seconds, and answers nothing, is gone. Then the next that asks
  takes them. Without a page, a tool says to open the app.

The tools leave a game on real devices alone. `simulator_run` runs on simulated devices whatever the target, without changing it:
with real devices, the simulation plays out of sight, and the person keeps seeing the real root, in the mode they chose, until they
pick simulated devices themselves. A build of an agent, by `simulator_build` or `simulator_run`, gives the admin page none of its
setups; the person's own build gives them, once real devices are the target ([build and run](app.md#build-and-run)).

Simulated devices, as in [the app](app.md#the-target). A device is its number, counted from 0 as in `scenario.json`, or its name;
places are in metres. A simulated player's device that a tool presses or moves is taken over first, as in the app: the player stops
playing it.

| Tool | What it does |
| --- | --- |
| `simulator_build` | Builds, as the hammer does, from the files on disk. Returns `ok` and the diagnostics. |
| `simulator_run` | Builds and runs (**▶**) on the simulated devices: a new simulation, with its simulated players. Returns its state. |
| `simulator_state` | The time, `paused`, the `speed`, and each device: on or off, its screen (`shown`), its state, where it stands, `taken`. With `view: "root"`, what the root knows instead, as `real_state` gives it. |
| `simulator_log` | The event log. God view: what changed on each device (`on`, `shown`, `state`, `status`, `error`, `problem`) and each press, hold and release and each card held to a reader or taken away, by whoever, from second `since` of the game, at most `limit` (200); with `trace`, also the engine's log of the radio and of movement. Root view: the root's encounters after number `since`. |
| `simulator_add_device` | Given `device`, one that is off, or joins later, is switched on, and its player walks. Given `name`, `className`, `x`, `y`, and perhaps `player` and `values`, a new device: the simulation is played again from the start with it, as the engine takes its devices when it starts. `scenario.json` stays as it is. |
| `simulator_remove_device` | Switches a device off: it leaves, as at its `leavesAt`. |
| `simulator_press`, `simulator_hold`, `simulator_release` | A device's `button`. A press says whether it was `accepted`. |
| `simulator_present_card` | A player (`device`) holds a `card` to a `station` with a reader, by default the one they touch, for an `input` (`tap`): a visit, as a card's button does in the app ([cards](cards.md#in-the-simulator)). The player must be at touch distance. Returns the visit's `outcome`, what was `applied` and `refused`, and the card. |
| `simulator_withdraw_card` | Takes a `card` away from its reader. |
| `simulator_move` | Moves a device to `x`, `y`. |
| `simulator_take_over` | Takes a simulated player over, or gives them back with `taken: false`. |
| `simulator_speed` | How fast time passes: 1 is real time, up to 20. |
| `simulator_pause`, `simulator_resume` | Pauses the game as the page's pause does, and starts it again. |
| `simulator_step` | Lets `seconds` pass (1 to 600) while paused. |

Real games: the root of `tet studio`, the device at its USB or this computer ([the root](admin.md#the-root)).

| Tool | What it does |
| --- | --- |
| `real_state` | What the root knows: its status, its devices, and with a full root its live view, shared values and parameters; what the root refuses is listed under `refused`. With `log`, its encounters after number `since`. Changes nothing. |
| `real_correct` | Changes the live game, with one of the root's corrections, as on the admin page: `values` of a `device` (its MAC; codes, or `code.key`, to numbers; [corrections](full-root.md#corrections)), a `shared` value (`change` `set` or `add`, `slot`, `amount`, `after`), or a `conflict` (`answer` `apply` or `dismiss`, `device`, `time`). It needs `confirm: true`, and its description tells the agent to use it only when the person asks. |

The simulation is the app's own, not a second one in Node: what the agent does, the person sees once simulated devices are the
target, and the tools need no other copy of the simulator.

## What a game's code can do

Building a game runs its code on your computer, in a process of its own (`tooling/src/confine.cjs`). It can read Tet and the npm packages beside it. It cannot read your other files, write any, start programs, use the network or see the environment.

NOTE: this is no wall against an attacker. Node.js does not promise that its permissions hold, and before Node.js 25 they leave out the network, which only JavaScript then blocks. The code can keep the computer busy for two minutes, and make up what the build and the test say. What you do not trust belongs in a container.

## See

- [Tutorial](tutorial.md): the first game.
- [Errors and limits](errors.md): what the build says.
- [Compiler](compiler.md): how it works inside.
