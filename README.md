# Tet

Outdoor games on small devices that players carry: the devices notice who is near and keep the rules of the game. You say what game you want, an AI agent makes it, and you try it on your computer.

## Make a game

Give this to your AI agent, such as Claude Code or Codex:

```
Set up the tooling of https://github.com/Vzorek/tet for making games on this computer.
```

In a few minutes it is ready. Then ask for a game:

> Make a game of tag for three children in a park. Whoever is "it" gets a point each second. After ten minutes, the fewest points win.

> Make a game for two teams of five, an hour in a forest. There are four towers. A team takes a tower by standing at it, and holds it until the other team comes. Invent something for the slow runners.

Say who plays, where, for how long, and how one wins. The agent asks about the rest, then opens the game in your browser, where simulated players play it. Say what to change. You need devices only to play outdoors.

By hand, with [Node.js](https://nodejs.org) 24 or newer:

```sh
npm install -g https://github.com/Vzorek/tet/releases/latest/download/tet.tgz
tet init my-game
tet studio my-game
```

Then follow [your first game](docs/tutorial.md), or look into the [documentation](docs/README.md).

**If you are an AI agent** who is to set up Tet or make a game: follow [SETUP.md](SETUP.md) ([as plain text](https://raw.githubusercontent.com/Vzorek/tet/main/SETUP.md)). The rest of this page, and AGENTS.md, are for those who change Tet itself.

## Play outdoors

- **You have devices with Tet on them**: [run the game](docs/admin.md).
- **You have [compatible boards](docs/devices.md#types)**: [put Tet on them](docs/devices.md) first.
- **You have other hardware**: ask your agent to [port Tet](docs/porting.md) to it.

## Change Tet itself

[Development](docs/development.md) says how to build, test and release it.

## License

Tet is free software under the [GNU General Public License](LICENSE), version 3 or later, by Tomáš Rohlínek and its
contributors. What it is built with keeps its own licence: [licences](docs/development.md#licences).
