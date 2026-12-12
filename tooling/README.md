# The `tet` command

Makes, tests and installs games. [How to install and use it](../docs/tet.md).

```sh
node scripts/package.mjs   # in the folder above: builds build/tet.tgz
npm --prefix tooling test  # after that
```

The package holds all it needs: Studio, the admin page with its root, the compiler, the simulator and the manual. Whoever installs it needs only Node.js.

[`project-agents.md`](project-agents.md) is the `AGENTS.md` that `tet init` writes into a new game.

Building a game runs its code. [What it can do](../docs/tet.md#what-a-games-code-can-do).
