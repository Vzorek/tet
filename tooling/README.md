# TET tooling

One Node.js package for local TET development. Requires Node.js 24 or newer.
The package is currently built locally; it has not been published to npm.

From the repository, after installing the Studio and compiler dependencies and
building their WASM assets:

```sh
npm --prefix studio run build
npm --prefix tet/tooling ci
(cd tet/tooling && npm pack)
npm install -g ./tet/tooling/tet-tooling-0.1.0.tgz
```

The tarball includes Studio, the compiler adapter, simulator WASM and RootProxy
WASM. Consumers need Node.js; they do not need this repository, Emscripten or a
C++ compiler. npm installs the runtime dependencies, including serial bindings.
The installed package runs offline after installation.

```sh
tet init my-game
tet studio my-game
tet build my-game
tet test my-game
tet devices
tet deploy my-game --port /dev/ttyUSB0
tet monitor --port /dev/ttyUSB0
```

Omit the directory to use the current directory. `--json` produces compact JSON;
builds/tests return a nonzero exit code on failure. `studio --no-open` prints the
local URL without opening a browser; `--listen 5187` selects a fixed port.
Ctrl+C stops the preview server. No service is installed in the background.

Configure a local MCP client to launch the installed executable:

```json
{
  "mcpServers": {
    "tet": {
      "command": "tet",
      "args": ["mcp", "/absolute/path/to/my-game"]
    }
  }
}
```

If the client cannot find globally installed npm executables, use its absolute
path or launch `node` with the absolute path to this package's `src/cli.mjs`.
The agent retains its own authentication; TET does not use provider credentials.

See [the feature design](../docs/local-tooling.md) ([installed copy](dist/local-tooling.md)) for storage, tests, MCP,
security constraints, platform evidence and extraction boundaries.
