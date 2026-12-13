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
- **`--listen <port>`**: at this port.

### `tet root [folder]`

The admin page and the root of `tet studio` without Studio, for a computer without a screen, such as a Raspberry Pi. It prints the page's address.

- **`--listen <port>`**: at this port; 8787 if not given.
- **`--address <ip>`**: at this address of the computer; `127.0.0.1` if not given. Anyone who reaches the page controls the root.

### `tet build [folder]`

[Checks](errors.md) the game and its [setups](setups.md), and writes `.tet/game.tet`, the file to [install](admin.md#prepare), and each setup to `.tet/setups/<number>.json`, for the admin page. Only Studio checks that the game fits in a device's memory.

### `tet bundle [folder]`

Builds the game as `tet build` does, and writes `.tet/game.tet-bundle` too: the game and its setups in one file, a
[bundle](setups.md#bundles), to open in the app or on the admin page.

- **`--game-only`**: the game alone, without its setups.

### `tet test [folder]`

Builds the game, plays the `actions` of `scenario.json`, and checks `expectations.json`. The simulated players do not play, and the game is paused until an action starts it:

```json
"actions": [
  { "time": 3000, "type": "command", "name": "start" },
  { "time": 4500, "type": "input", "device": 1, "name": "chop" }
]
```

The time is in ms; `pause`, `create`, which makes a new session after a pause, and `move` with `x` and `y`, work too. It says which actions were accepted, what changed on the screens, and how the devices are at the end. All that happened, with the radio messages, is in `.tet/trace.json`.

### `tet docs [<page>]`

Prints a page of this manual, such as `tet docs rules`, or the list of them.

### `tet devices`

Lists the serial ports; devices connected by USB are among them.

### `tet deploy [folder] --port <port>`

Builds the game and installs it on the root at this port, if no game runs there. Preparing and starting it is for the [admin page](admin.md).

Given a [bundle](setups.md#bundles) in place of the folder, such as `tet deploy game.tet-bundle --port /dev/ttyACM0`, it installs the
bundle's game without building. Its setups are for the admin page.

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

## AI agents

Start the agent in the folder of the game. Its `AGENTS.md` tells it how to make a game; add your own wishes there. The agent edits the files and runs `tet`.

`.mcp.json` also gives it `tet` as an MCP server, with tools to read and write the project, build it, run the scenario and read this manual. For an agent that keeps its settings elsewhere, the command is `tet mcp <folder>`.

## What a game's code can do

Building a game runs its code on your computer, in a process of its own (`tooling/src/confine.cjs`). It can read Tet and the npm packages beside it. It cannot read your other files, write any, start programs, use the network or see the environment.

NOTE: this is no wall against an attacker. Node.js does not promise that its permissions hold, and before Node.js 25 they leave out the network, which only JavaScript then blocks. The code can keep the computer busy for two minutes, and make up what the build and the test say. What you do not trust belongs in a container.

## See

- [Tutorial](tutorial.md): the first game.
- [Errors and limits](errors.md): what the build says.
- [Compiler](compiler.md): how it works inside.
