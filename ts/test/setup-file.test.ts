import assert from "node:assert/strict";
import { mkdir, mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { buildGame } from "../analysis/game-build.js";

// Setup files (docs/setups.md): checked against the built game, and written as the admin page's setup form takes them.
const authoring = JSON.stringify(fileURLToPath(new URL("../../games/authoring.js", import.meta.url)));

const game = `import { definePackage, defineGame, deviceClass, setup, number } from ${authoring};
export const game = defineGame({ params: { rounds: setup.number({ min: 1, max: 5 }) } });
const teamNames = setup.names({ min: 2, max: 3 });
export const player = deviceClass({ name: "player", params: {
  team: setup.key(teamNames), captain: setup.Flag(), level: setup.number({ min: 0, max: 2 }, { values: { low: 0, mid: 1, high: 2 } }),
}, state: { local: { n: number({ min: 0, max: 9 }, 0) } } });
player.on("go", player.state.local.n.add(1)).precondition(player.state.local.n.atMost(8));
export default definePackage({ root: "full", classes: [player] });
`;

const setupOf = (body: string) => `import { defineSetup } from ${authoring};
import * as rules from "../game.js";
export default defineSetup(rules, ${body});
`;

type Built = { errors: string[]; files: Record<string, string> };
async function build(setups: Record<string, string>): Promise<Built> {
  const dir = await mkdtemp(join(tmpdir(), "tet-setup-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "game.ts"), game);
    await mkdir(join(dir, "setups"));
    for (const [name, body] of Object.entries(setups)) await writeFile(join(dir, "setups", name), setupOf(body));
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: {
      strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true,
    }, include: ["game.ts", "setups/*.ts"] }));
    const result = await buildGame(join(dir, "tsconfig.json"), join(dir, "out"), { resourceLimit: 10_000_000 });
    const errors = result.diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error)
      .map(item => `${item.file ? item.file.fileName.replace(/^.*\//, "") + ": " : ""}${ts.flattenDiagnosticMessageText(item.messageText, "\n")}`);
    const files = Object.fromEntries(await Promise.all(result.files.filter(file => /setup-\d+\.json$/.test(file))
      .map(async file => [file.replace(/^.*\//, ""), await readFile(file, "utf8")] as const)));
    return { errors, files };
  } finally { await rm(dir, { recursive: true, force: true }); }
}

test("a setup file becomes the setup form's rows, with names and labels as numbers", async () => {
  const built = await build({ "two-teams.ts": `{
    number: 4,
    values: { rounds: 3, teamNames: ["Foxes", "Owls"] },
    devices: [
      { name: "A", class: "player", values: { team: "Owls", captain: true, level: "mid" } },
      { mac: "02:00:00:00:00:01", values: { team: 0 } },
    ],
  }` });
  assert.deepEqual(built.errors, []);
  const { game: name, ...setup } = JSON.parse(built.files["setup-4.json"]);
  assert.match(name, /^tet-setup-/);
  assert.deepEqual(setup, {
    number: 4, name: "two-teams", values: "teamNames=Foxes,Owls rounds=3",
    devices: "name=A player team=1 captain=1 level=1\n020000000001 team=0", cards: "",
  });
});

test("the build refuses a setup that does not fit the game, where it is wrong", async () => {
  const built = await build({
    "a.ts": `{ number: 1, values: { rounds: 9, teamNames: ["Foxes"], speed: 2 }, devices: [
      { name: "A", class: "player", values: { team: "Wolves", captain: true, level: "top" } },
      { name: "B", class: "player" },
      { name: "toolongforaname", values: { colour: 1 } },
    ] }`,
    "b.ts": `{ number: 1, values: { rounds: 1, teamNames: ["Foxes", "Owls"] } }`,
  });
  assert.deepEqual(built.files, {});
  assert.deepEqual(built.errors.sort(), [
    "a.ts: A device's name is 1 to 12 letters, digits, '-' or '_'.",
    "a.ts: Class player needs captain in its row.",
    "a.ts: Class player needs level in its row.",
    "a.ts: Class player needs team in its row.",
    "a.ts: The game has no setup value colour.",
    "a.ts: The game has no setup value speed.",
    "a.ts: level is a whole number from 0 to 2, or one of low, mid, high.",
    "a.ts: rounds is a whole number from 1 to 5.",
    "a.ts: team is one of the names teamNames: Foxes, or its number from 0.",
    "a.ts: teamNames has 1 names; the game takes 2 to 3.",
    "b.ts: Setup number 1 is also setups/a.ts's: each setup has its own.",
  ].sort());
});
