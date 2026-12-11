# Set up Tet to make games

Instructions for an AI agent whose person wants to make games with Tet. All you need is Node.js and one command: no checkout of this repository, no compiler. To change Tet itself, read [development](docs/development.md) and [AGENTS.md](AGENTS.md) instead.

## 1. Node.js

```sh
node --version
```

It must say `v24` or more. If it does not:

- **Windows**: `winget install OpenJS.NodeJS.LTS`
- **macOS**: `brew install node`; without Homebrew, as on Linux
- **Linux**: with [nvm](https://github.com/nvm-sh/nvm), which needs no `sudo`:

  ```sh
  curl -fsSL https://raw.githubusercontent.com/nvm-sh/nvm/v0.40.3/install.sh | bash
  . ~/.nvm/nvm.sh && nvm install 24
  ```

A new terminal finds it. The one that is open may not.

## 2. Tet

```sh
npm install -g https://github.com/Vzorek/tet/releases/latest/download/tet.tgz
```

The same on every system. It takes 200 MB of disk. Run it again for a newer version.

- **A warning about install scripts**: it works without them.
- **`EACCES`**: do not use `sudo`. Run `npm config set prefix ~/.local`, put `~/.local/bin` in the `PATH`, and try again.
- **Windows says that running scripts is disabled**: write `npm.cmd` and `tet.cmd` instead of `npm` and `tet`.
- **`404`**: there is no release yet. Tell the person, and stop.

## 3. Check

In a folder for temporary files:

```sh
tet --version
tet init tet-check
tet test tet-check
```

The last one takes some seconds and says `"ok": true`. Then delete `tet-check`.

## 4. Make a game

Tell the person that Tet is ready, and ask what game they want. When they say:

1. Run `tet init <name>` in the folder where their projects are.
2. Read `AGENTS.md` in the new folder, and do as it says. Stay in that folder.
