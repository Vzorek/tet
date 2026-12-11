# The `tet` command

`tet` makes, tests and installs games from a terminal. The usual way is [Studio](tutorial.md), in a browser. `tet` is for your own editor, for scripts, and for AI agents.

```sh
tet init my-game
tet studio my-game
tet test my-game
tet deploy my-game --port /dev/ttyACM0
```

Without a folder, a command takes the current one.

## Install

With Node.js 24 or newer, CMake and Emscripten, in a checkout of this repository:

```sh
npm ci --prefix ts
npm ci --prefix studio
npm --prefix studio run build:wasm
npm --prefix studio run build:deployment
npm --prefix studio run build
npm --prefix tooling ci
(cd tooling && npm pack)
npm install -g ./tooling/tet-tooling-0.1.0.tgz
```

The `.tgz` can be installed on other computers with only Node.js. Installing needs the internet; `tet` itself does not.

## Commands

### `tet init <folder>`

Makes a project with the example game.

### `tet studio [folder]`

Opens Studio on the project. Files are saved in the folder; **Reload from disk** takes what another editor has changed.

- **`--no-open`**: prints the address instead of opening a browser.
- **`--listen <port>`**: at this port.

### `tet build [folder]`

[Checks](errors.md) the game and writes `.tet/game.tet`, the file to [install](admin.md#prepare). Only Studio checks that the game fits in a device's memory.

### `tet test [folder]`

Builds the game, plays the `actions` of `scenario.json`, and checks `expectations.json`. The simulated players do not play, and the game is paused until an action starts it:

```json
"actions": [
  { "time": 3000, "type": "command", "name": "start" },
  { "time": 4500, "type": "input", "device": 1, "name": "chop" }
]
```

The time is in ms; `pause`, and `move` with `x` and `y`, work too. Writes what happened to `.tet/trace.json`.

### `tet devices`

Lists the serial ports; devices connected by USB are among them.

### `tet deploy [folder] --port <port>`

Builds the game and installs it on the root at this port, if no game runs there. Preparing and starting it is for the [admin page](admin.md).

### `tet monitor --port <port>`

Prints what the device says.

### `tet mcp [folder]`

Serves the project to an AI agent. See [below](#ai-agents).

The result is JSON; with `--json`, on one line. A build or test that fails ends with a code other than 0.

## A project

- **`game.ts`**: the game, with other `.ts` files it imports.
- **`players.ts`**, **`scenario.json`**: [simulated players](tutorial.md#more-about-the-simulator). `scenario.json` is needed.
- **`game.build.json`**: `{ "name": "campfire", "revision": 2 }`.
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

Point the agent's MCP client at the project:

```json
{
  "mcpServers": {
    "tet": { "command": "tet", "args": ["mcp", "/path/to/my-game"] }
  }
}
```

The agent can read and write the project's files, build, and run the scenario. It has no tool for devices or other files.

NOTE: building a game runs its code on your computer, so let only an agent that you trust do it.

## See

- [Tutorial](tutorial.md): the first game.
- [Errors and limits](errors.md): what the build says.
- [Compiler](compiler.md): how it works inside.
