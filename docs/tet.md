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
- **`--session <name>`**: an [agent session](#agents-in-the-app) of the project instead, with this name: Studio, and a game on
  simulated devices of its own, without the admin page or a root. The MCP server starts these by itself. A name is small letters,
  digits and `-`, up to 32 of them, not digits alone, which are a port, and not `person`. As a session has no root, `--session` and
  `--port` exclude each other, and `tet root` takes no `--session`; `tet` refuses either before it opens anything.

Without `--listen`, each project has a port of its own, so that its address stays the same from one run to the next: the browser
keeps what the app remembers by the address (the target, the test sessions and **Don't ask again**, the game's setups, the
simulated root's workspace), and loses it at another. The first time it is one from 20000 to 29999, chosen by the folder's path; if
another program has it, the next free one. The port it listens at is kept in `.tet/studio-port` and taken again the next time
(`projectPort` and `keepPort` in `tooling/src/server.mjs`). An agent session has a port of its own in the same way, chosen by the
folder's path and the session's name, and kept in `.tet/sessions/<name>/port`.

Studio's access token, which the printed address holds and each request of its page gives, is kept too, in `.tet/studio-token`, or
`.tet/sessions/<name>/token`, readable by its owner alone (`accessToken` in `tooling/src/server.mjs`). So a page that stayed open goes on
once `tet studio` is started again in the folder, and saves what was typed meanwhile. With a new token at each start, it could never
save again. Whoever can read the folder's `.tet/` could already read the token of a `tet studio` that runs, in `.tet/studio.json`; other
sites are refused by their `Origin`, token or not. Deleting the file makes the next start take a new one. `.tet/.gitignore`, written with it,
keeps the whole folder out of the author's Git repository.

### `tet root [folder]`

The admin page and the root of `tet studio` without Studio, for a computer without a screen, such as a Raspberry Pi. It prints the page's address.

- **`--listen <port>`**: at this port; 8787 if not given.
- **`--address <ip>`**: at this address of the computer; `127.0.0.1` if not given, `0.0.0.0` (or `::`) for all of them. Anyone who
  reaches the page controls the root. Bound to all, it prints its address on this computer; from another, open it at this computer's
  address or name, such as `http://192.168.1.20:8787/admin/` or `http://raspberrypi.local:8787/admin/`.

It answers only a request whose `Host` names its port at an address or a name of this computer: the address it is bound to, the
address of this computer that the request came to, `localhost` when that is a loopback one, or the computer's name, also with
`.local`. A request whose page says another `Origin` than that `Host` is refused as well (`trusted` in `tooling/src/server.mjs`).
This keeps other sites out: a page elsewhere can neither ask it, nor reach it by a name of its own that it makes lead to this
computer (DNS rebinding). A name of the computer that the network knows by other means, such as a DNS entry of a router, is not
known to it: open it by the computer's address or its own name then.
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
goes when the first stops, also when its terminal is closed; one left by a process that no longer runs is taken over. It is taken
over by moving it aside and checking that what was moved is the lock that was read: of two that take over the same one at once, the
one that moved the other's new lock puts it back and gives way, so that one alone holds the folder.

An agent session is held the same way, by its own folder, `.tet/sessions/<name>/`, with its own `tet.lock`: one process a session,
one session a port, beside the person's `tet studio` and other sessions of the folder.

### `tet build [folder]`

[Checks](errors.md) the game and its [setups](setups.md), and writes `.tet/game.tet`, the file to [install](admin.md#prepare), `.tet/names.txt`, the [names](admin.md#names) of its values for the admin page, and each setup to `.tet/setups/<number>.json`, for the admin page. As Studio does, it loads each class into the devices' engine, the one `tet test` plays in, to check that it fits in a device's memory and renders. Its JSON says what the package's bytes go to, as `sizes`: `total` and `limit` (65536), each class's `logic`, each adapter's `code`, the `invariants` and the `rest` ([package size](compiler.md#package-size)).

### `tet bundle [folder]`

Builds the game as `tet build` does, and writes `.tet/game.tet-bundle` too: the game, its names and its setups in one file, a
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

The time is in ms; `pause`, `create`, which makes a new session after a pause, and `move` with `x` and `y`, work too. A `start` or `pause` with `"in": <s>`, in seconds as on the console, is [scheduled](sessions.md#scheduled-starts-and-pauses) that long after the action on the session clock, and its result says its `entry`, its number in the timeline; `{ "type": "command", "name": "cancel", "entry": 3 }` cancels one, and `{ "type": "command", "name": "next" }` does the next prepared step of the [game's schedule](rules.md#schedule) now; `{ "type": "command", "name": "end", "entry": 1 }` ends the [lasting event](sessions.md#lasting-events) numbered 1 in the timeline now, with `"length": <s>` makes it last that many seconds from its start, and with `"extend": <s>` that much longer, as `end <n>` on the console. A card is held to a station's reader and taken away again with `{ "type": "present", "card": "Truck 1", "device": 1, "input": "buy" }` and `{ "type": "withdraw", "card": "Truck 1" }` ([cards](cards.md#in-the-simulator)); a visit is accepted once it is on the card. A device with `joinsAt` or `leavesAt` is switched on or off that many seconds after the first `start`, as in Studio ([`scenario.json`](tutorial.md#scenariojson)). It says which actions were accepted, what changed on the screens, who joined and left, and how the devices are at the end. All that happened, with the radio messages, is in `.tet/trace.json`.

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

A `scenario.json` or `expectations.json` that cannot be played or checked ends the test, as does an action the engine refuses, such as an input to a device that is off or carries no device (`"device": false`). The result says why in `error`, with what was played before, and so does `.tet/trace.json`. Mistakes of `scenario.json` that Studio's **▶** lists, such as a class that the game lacks or a missing comma, are said as there, each with its line and column, before anything is played (`scenarioMistakes` in `studio/src/scenario.ts`). So does a build or a test that cannot run at all, such as one whose `game.build.json` is wrong or that takes longer than two minutes.

### `tet test [folder] --explore`

Plays the game many times at random, to find what a scenario's few actions miss. Each run, a *seed*, plays `scenario.json`'s
devices, cards and values, with the simulated players of `players.ts`, the way Studio's **▶** plays them: the game is made
ready as the admin page makes it, and starts (`SimulatedGame` in `studio/simulator/game.js`). The scenario's `actions` are
not played. In their place, from the seed alone:

- each device with a class presses its buttons, and holds the ones it holds, every 1 to 15 s, among the buttons of its
  [adapter](screens.md) and the inputs the scenario's actions give it;
- each device other than the root takes a step of 1 to 10 m every 10 to 60 s, unless `players.ts` walks some of them:
  then those walk, and the others stay where the scenario puts them, where `players.ts` sends its players;
- each device loses power about once in five minutes, the root once in fifteen, for 1 to 20 s, and boots again from its
  journal; a root restart pauses the game ([sessions](sessions.md#scheduled-starts-and-pauses)), so 10 s after the root
  is back the organizer starts it again, if it ran when the root lost its power;
- a device other than the root joins late, in the first half, about one time in three, and leaves for good, in the second
  half, about one time in five, unless the scenario gives its `joinsAt` or `leavesAt`;
- each card is held to a reader of a device that is on every 15 to 60 s, for 1 to 5 s, with no input or one the scenario's
  `present` actions give.

A visit that a simulated player cannot make, to a station that is off or out of reach, is not made, and is no finding.
The radio loses nothing: the simulator has no packet loss. The organizer does nothing else: no pause, schedule step or
correction.

- **`--seeds <n>`**: seeds 1 to `n`, 10 unless said.
- **`--minutes <m>`**: game time of each seed, 10 unless said.
- **`--seed <s>`**: seed `s` alone, to play a finding again. A seed plays the same each time.

A seed of ten minutes takes seconds. The result, in JSON:

- **`findings`**: each with the `seed` and the `time`, in seconds since the start, that show it:
  - `hardError`: a device's [error](troubleshooting.md#a-device-shows-an-error), such as `StorageFull` or `Requests`,
    with its reason in `problem`, such as what a render threw,
    or a problem that lasts 30 s (`LASTING`): a device that has just booted waits for its setup for a few seconds, which
    is no finding;
  - `invariant`: one of the game's [invariants](rules.md#invariants) that did not hold on the full root, or threw
    (`threw`);
  - `journal`: a device whose journal took more bytes an hour than its journal holds for the session's
    `expectedHours`, 8 unless `definePackage` says: GAME1025 estimates this for a tick at build, this measures what play
    writes, snapshots and all ([the journal](storage.md#the-journal)). Its journal is the one the simulator gives it, as
    its board has ([in the simulator](storage.md#in-the-simulator));
  - `players`: `players.ts` threw;
  - `engine`: the game could not be made ready, or the engine failed.
- **`neverAccepted`**: the rules, and the arms of a [`guards()`](rules.md#guardswhentest-actionelseaction), that applied
  on no device and no card in any seed: what no button, move or visit reached. Each is a `class` and a `rule`, named as
  in the build's names table (`names.txt`, [compiler](compiler.md)), an arm by the start of its source. A rule counts
  once its action applied, also when its event was then refused for want of room, and a transaction's check once it
  held. A change of a runtime param is not listed, as the organizer does nothing here; a reaction to a timeline event
  that only the organizer's step of the [schedule](rules.md#schedule) sends is, for the same reason.
- **`journal`**: the journal that fills soonest: the bytes an hour that the `device` wrote, the `seed`, the `capacity` of
  its journal in bytes, the `hours` it holds of them and the `expectedHours`.
- **`timeline`**: the most bytes of the session's [timeline](sessions.md#the-timeline) used, of its `capacity`, with the
  `seed`.
- **`inDoubt`**: the parts of [trades](rules.md#transactions) that a device gave up, which settled by their mode as
  `onPart` says, `assumeFailed` or `assumeSucceeded`, over all seeds, and the seeds they were in: how often that choice
  matters in play.

Any finding fails it, with a code other than 0; `neverAccepted`, `journal`, `timeline` and `inDoubt` only inform. It runs on demand, and over a game of the tooling's tests in their suite, never at build: it takes seconds to
minutes. The engine counts what it reports (`coverage`, `journalWritten`, `journalBytes`, `givenUp`, `timelineBytes` and `violations`
in `simulator/engine.cpp`, by `bayou::applied_probe` and `LocalPlay::given_up`); `explore` in `tooling/src/explore.mjs`
plays the seeds.

### `tet docs [<page>]`

Prints a page of this manual, such as `tet docs rules`, or the list of them.

### `tet devices`

Lists the serial ports; devices connected by USB are among them.

### `tet deploy [folder] --port <port>`

Builds the game and installs it on the root at this port, if no game runs there. Preparing and starting it is for the [admin page](admin.md).
A build that the root would not play, as it holds another build of the game of its revision or a newer one, takes the revision one
above the newest there, as **▶** does in [the app](app.md#build-and-run): `tet deploy` builds again with it, says it as `raised` in its
result, and, once the root has taken the game, writes it to `game.build.json`, which a project without one gets then. A deploy that
the root refuses, such as while a game runs there, leaves `game.build.json` as it was, so that the revision is not raised for nothing.

Given a [bundle](setups.md#bundles) in place of the folder, such as `tet deploy game.tet-bundle --port /dev/ttyACM0`, it installs the
bundle's game without building, of the revision it has. Its setups and names are for the admin page.

After installing, it reads the root's games: if the root then plays another build of the game, of a newer revision, the deploy is
refused, as the admin page refuses such a bundle: `The root plays another build of trail: revision 2 of the bundle is not the newest
there.` The game stays installed on the root. A refusal is a result, `ok: false` with the `error`, and ends with a code other than 0
(`install` in `tooling/src/cli.mjs`).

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

- **`device`**, **`field`**, **`equals`**: how a device is at the end. Devices are counted from 0, as in the scenario. `field` is `shown`, the text its render set (`text`); `told`, the last other call of its render API, as `leds.fill(65280)`; `status`, `Loaded` when it plays; `error`, `null` for none; `problem`, `""` for none; or `state`, its bytes in a list.
- **`action`**, **`accepted`**: whether the press of a button was taken. Actions are counted from 0, in order of time.

A device that ends with an error or a problem fails the test, unless an assertion is about it: one about the device's `error` expects its error, one about its `problem` its problem, and checks it as any assertion does (`expectedFaults` in `tooling/src/expectations.mjs`). An error or a problem no assertion is about still fails it.

A render's call out of range, such as LED 12, which the board ignores, is a warning: `tet test` lists each once under `warnings`, with its device, and they do not fail the test ([screens](screens.md#what-a-device-can-do)).

## AI agents

Start the agent in the folder of the game. Its `AGENTS.md` tells it how to make a game; add your own wishes there. The agent edits the files and runs `tet`.

`.mcp.json` also gives it `tet` as an MCP server, with tools to read and write the project, build it, run the scenario and read this manual. For an agent that keeps its settings elsewhere, the command is `tet mcp <folder>`.

### Agents in the app

Each game that runs, on real devices or simulated ones, runs in a session of its own, on a port of its own: one game a session.

- **The person's session** is their `tet studio`, with its target, its view and its root, as above. An agent's tools leave it alone
  unless told to act there (below).
- **The agent's session** is where the simulator tools play: a `tet studio --session agent` of the project, with a page and a
  simulated game of its own. The MCP server starts it on the first simulator tool, and takes it up again while it runs; it stops
  when the MCP server that started it stops. Each tool's result names it, with its address, `session.address`: the person opens it
  to watch the game and play along. The instructions that `tet init` writes for agents (`tooling/project-agents.md`) have the agent run
  the game before it gives the address, as a page with nothing running does not say how to start, and say that it works only while
  the agent runs; for a page that stays, the person runs `tet studio` themselves.

An agent session edits the project's own files, the ones that the person's Studio edits, but its game is its own: its time, its
players, its simulated root and what Prepare made there (`.tet/sessions/<name>/kept.json`, as the app keeps it for a simulation).

**Choosing a session.** Each simulator tool takes `session`, the name of a session, or the port of one that runs, as a number or
as digits in a text (`"24567"`), which no session's name is. Without it, the tool acts on the agent's own, `agent`. A name that does not run is started, so an agent can play two games side by side. `person`, or
the port of the person's `tet studio`, is the person's own session; no agent session takes that name. `real_state` and `real_correct`
take no session: they act on the root of the person's `tet studio` or `tet root`.

**The person's session.** Told to, an agent plays in the person's own page: the tools then act on the simulation that page shows,
as the person's own buttons do, and the agent's tool descriptions say to do so only when the person asks. `tet studio` passes each
request to the page, which takes it from `/api/tet/agent/next`, waiting for one, and answers at `/api/tet/agent/answer`
(`PageChannel` in `tooling/src/agent.mjs`; `connectAgent` in `studio/src/agent.ts`). The page builds the files on disk, taking up
what changed there first, and runs as the hammer and **▶** do; the rest is the simulator's `tetSimulator.agent`, as in a session
(`agentAnswer` in `studio/src/main.ts`). If two pages are open, the first that asked takes every request, for as long as it stays
open: each names itself (`page` in what it sends to `/api/tet/agent/next`), and one that has not asked again for 3 seconds, and
answers nothing, is gone. A page asks again only once it has answered what it took, and each load of the app names itself anew: so a
page that asks for the first time while the one that takes the requests holds one it has not answered, and has not asked since, is
that page reloaded, and a page that asks under its own name while it holds one lost it. Either way the request goes back to the queue
at once, and the page that takes the requests now gets it, rather than the agent waiting out the 180 seconds that a request has for an
answer. A page that is opened while another works on a long request, such as a build, is taken for it reloaded too, and gets that
request again: the agent gets the first answer of the two. Without a page, a tool says to open the app. An agent's build there gives the real root's page none of its
setups.

`simulator_run` there plays on simulated devices. While the page shows real devices, it is refused, unless the call says
`switchTarget: true`: then the page switches to simulated devices, as the person's own switch does, and runs. It is refused whenever
the target is real devices, live game or not: whether a game is live is the root's to say, a real root the person watches is left
for a simulation only on purpose, and an agent that was not asked to switch has its own session.

**How it runs.** The session's game runs in Node: Studio's own simulated game (`SimulatedGame`, `studio/simulator/game.js`, with the
methods its worker answers, `studio/simulator/methods.js`) in a process of its own, as a game's code runs
([what a game's code can do](#what-a-games-code-can-do); `tooling/src/session-engine.mjs`). `SimulatedSession`
(`tooling/src/session.mjs`) builds the files on disk as `tet build` does, checks `players.ts` and `scenario.json` as Studio does, lets
time pass as the simulator's page does, and answers an agent through the simulator's own agent (`tetSimulator.agent`,
`studio/simulator/agent.js`). A step that takes more than 10 seconds, such as `players.ts` that loops without an end, stops the
game, as on the page. Running the Studio page itself in a browser without a screen was the other way; it needs a browser that Tet
cannot count on being there, as it installs none, and a page the person opened would then run a second game rather than watch the
first.

**A page that watches.** The session serves Studio, as `tet studio` does, at its own address. Opened, the page shows the session's
game, in Play, and asks the session for what it shows and what it does, as the simulator's page asks its worker (`watch` in
`studio/simulator/simulator.js`; `watchSession` in `studio/src/main.ts`): pressing, moving, taking a player over, Prepare, speed and
step act on the session's game, which the agent sees too. The page runs no game of its own: **▶** has the session build the files on
disk and play them anew (`runSession`), **Play it again from the start** has it play the same build again, and when an agent runs a
new game, the page shows that one. Its Prepare has the scenario's setup, without the game's own. It has only simulated devices: the
session serves neither the admin page nor a root.

The session's requests, with the session's access token:

- `/api/tet/agent`: an agent's, from the MCP server (`sessionsOf` in `tooling/src/agent.mjs`).
- `/api/tet/session/watch`: the number of the simulation that runs (`run`), what a page needs of its game (its name, buttons and
  scenario), and why it ended, if it did.
- `/api/tet/session/call`: a page's request of simulation `run`, as the simulator's page asks its worker, and the speed.
- `/api/tet/session/run`: a new game from the files on disk, or, with `again`, the same build again.

The session writes where it listens, and its access token, to `.tet/sessions/<name>/session.json`, readable by its owner alone, and
removes it when it stops, as `tet studio` does with `.tet/studio.json`. The MCP server finds a session by it, and the person's
`tet studio` or `tet root` by `.tet/studio.json` (`studioOf`), whose root it asks as the admin page does, at `/api/root`.

A `studio.json` can outlive its `tet`, such as one killed outright, and another project's `tet root` can take the same port since:
8787 is every project's. So the MCP server takes up a `studio.json` only while the process that wrote it runs, and names its project
in each request, by a hash of the project folder's path, in the header `X-Tet-Project` (`projectId` in `tooling/src/agent.mjs`).
A `tet` that serves another project refuses such a request before it acts on it, with `This tet serves another project`. The admin
page sends no such header, and is asked nothing.

What a session started by the MCP server says, such as its address or a crash of its engine, goes to `.tet/sessions/<name>/log`,
appended to, and not to the MCP server: a pipe there would end when the MCP server stops reading, and the session with its next
line. Two MCP servers that start the same session at once share it: the one whose session finds the folder held waits for the
other's to listen, and takes it up. An engine that stops while the session loads a game says so, as `The simulation's engine stopped
while it loaded the game`.

A device is its number, counted from 0 as in `scenario.json`, or its name; places are in metres. A simulated player's device that a
tool presses or moves is taken over first, as in the app: the player stops playing it.

| Tool | What it does |
| --- | --- |
| `simulator_build` | Builds, as the hammer does, from the files on disk. Returns `ok` and the diagnostics. |
| `simulator_run` | Builds and runs (**▶**) in the session: a new game, with its simulated players. Returns its state. |
| `simulator_state` | The time, `paused`, the `speed`, and each device: on or off, its screen (`shown`), its state, where it stands, `taken`. With `view: "root"`, what the root knows instead, as `real_state` gives it. |
| `simulator_log` | The event log. God view: what changed on each device (`on`, `shown`, `state`, `status`, `error`, `problem`) and each press, hold and release and each card held to a reader or taken away, by whoever, from second `since` of the game, at most `limit` (200); with `trace`, also the engine's log of the radio and of movement. Root view: the root's encounters after number `since`. |
| `simulator_add_device` | Given `device`, one that is off, or joins later, is switched on, and its player walks. Given `name`, `className`, `x`, `y`, and perhaps `player` and `values`, a new device: the game is played again from the start with it, as the engine takes its devices when it starts. `scenario.json` stays as it is. |
| `simulator_remove_device` | Switches a device off: it leaves, as at its `leavesAt`. |
| `simulator_press`, `simulator_hold`, `simulator_release` | A device's `button`. A press says whether it was `accepted`. |
| `simulator_present_card` | A player (`device`) holds a `card` to a `station` with a reader, by default the one they touch, for an `input` (none if left out, as on a real box): a visit, as a card's button does in the app ([cards](cards.md#in-the-simulator)). The player must be at touch distance. Returns the visit's `outcome`, what was `applied` and `refused`, and the card. |
| `simulator_withdraw_card` | Takes a `card` away from its reader. |
| `simulator_move` | Moves a device to `x`, `y`. |
| `simulator_take_over` | Takes a simulated player over, or gives them back with `taken: false`. |
| `simulator_speed` | How fast time passes: 1 is real time, up to 20. |
| `simulator_pause`, `simulator_resume` | Pauses the game as the page's pause does, and starts it again. |
| `simulator_step` | Lets `seconds` pass (1 to 600) while paused. |

Real games: the root of the person's `tet studio` or `tet root`, the device at its USB or this computer ([the root](admin.md#the-root)).

| Tool | What it does |
| --- | --- |
| `real_state` | What the root knows: its status, its devices, and with a full root its live view, shared values and parameters; what the root refuses is listed under `refused`. With `log`, its encounters after number `since`. Changes nothing. |
| `real_correct` | Changes the live game, with one of the root's corrections, as on the admin page: `values` of a `device` (its MAC; codes, or `code.key`, to numbers; [corrections](full-root.md#corrections)), a `shared` value (`change` `set` or `add`, `slot`, `amount`, `after`), or a `conflict` (`answer` `apply` or `dismiss`, `device`, `time`). It needs `confirm: true`, and its description tells the agent to use it only when the person asks. |

## What a game's code can do

Building a game runs its code on your computer, in a process of its own (`tooling/src/confine.cjs`). It can read Tet and the npm packages beside it. It cannot read your other files, write any, start programs, use the network or see the environment.

NOTE: this is no wall against an attacker. Node.js does not promise that its permissions hold, and before Node.js 25 they leave out the network, which only JavaScript then blocks. The code can keep the computer busy for two minutes, and make up what the build and the test say. What you do not trust belongs in a container.

## See

- [Tutorial](tutorial.md): the first game.
- [Errors and limits](errors.md): what the build says.
- [Compiler](compiler.md): how it works inside.
