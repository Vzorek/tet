import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { test } from "node:test";
import ts from "typescript";
import { buildGame } from "../analysis/game-build.js";

// A named state, oneOf(names, initial) (docs/state.md#oneof): one of a list of names, kept as its place from 0.

const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));

async function build(body: string) {
  const dir = await mkdtemp(join(tmpdir(), "tet-one-of-"));
  try {
    await writeFile(join(dir, "game.mts"), `import { definePackage, deviceClass, event, match, oneOf, setup, number } from ${JSON.stringify(authoring)};
const ways = ["up", "right", "down", "left"] as const;
const teams = setup.names({ min: 2, max: 5 });
${body}
`);
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: { strict: true, module: "NodeNext", target: "ES2022" }, files: ["game.mts"] }));
    const result = await buildGame(join(dir, "tsconfig.json"), join(dir, "out"));
    const errors = result.diagnostics.filter(d => d.category === ts.DiagnosticCategory.Error)
      .map(d => ts.flattenDiagnosticMessageText(d.messageText, "\n"));
    const logic = await Promise.all(result.files.filter(file => /class-\d+\.js$/.test(file)).map(file => readFile(file, "utf8")));
    return { errors, logic: logic.join("\n") };
  } finally { await rm(dir, { recursive: true, force: true }); }
}

test("a oneOf is its name's place: set, tested and matched by name, from its initial name", async () => {
  const built = await build(`
export const player = deviceClass({ name: "player", params: { team: setup.key(teams) }, state: { local: {
  heading: oneOf(ways, "right"), winner: oneOf(teams, teams[1]), steps: number({ min: 0, max: 9 }, 0),
} } });
const { heading, winner, steps } = player.state.local;
player.on("up", heading.set("up")).precondition(heading.isNot("down"));
player.on("step", match(heading).when("left", steps.set(3)).when("up", steps.set(0)).else(steps.set(1)));
const won = player.input("won", { team: event.key(teams) });
player.on(won, winner.set(won.team)).precondition(winner.is(player.params.team));
export default definePackage({ root: "full", classes: [player] });`);
  assert.deepEqual(built.errors, []);
  // Its range is its names, its start the initial name's place: right is 1 of 0..3, teams[1] 1 of 0..4.
  assert.match(built.logic, /api\.field\(\[\d+,0,3,0,1,/, "heading: 0..3 from 1");
  assert.match(built.logic, /api\.field\(\[\d+,0,4,0,1,/, "winner: 0..4 from 1");
  assert.match(built.logic, /n\.read\((\d+)\) !== 2;\nn\.set\(\1, 0\);/, "up sets 0 unless the heading is down, 2");
  assert.match(built.logic, /n\.read\(\d+\) === 3/, "match by left, 3");
});

test("a oneOf refuses a name it lacks, and a start none of its names", async () => {
  const unknown = await build(`
export const player = deviceClass({ name: "player", state: { local: { heading: oneOf(ways) } } });
player.on("go", player.state.local.heading.set("north" as "up"));
export default definePackage({ root: "full", classes: [player] });`);
  assert.match(unknown.errors.join("\n"), /"north" is none of up, right, down, left/);
  const start = await build(`
export const player = deviceClass({ name: "player", state: { local: { heading: oneOf(ways, "east" as "up") } } });
player.on("go", player.state.local.heading.set("up"));
export default definePackage({ root: "full", classes: [player] });`);
  assert.match(start.errors.join("\n"), /oneOf starts at one of its names: up, right, down, left/);
});
