import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { readDeviceClasses } from "../analysis/device-class.js";
import { buildGame, runGameDefinition } from "../analysis/game-build.js";
import type { GameModel } from "../analysis/game-model.js";
import { loadProject } from "../analysis/project.js";

// See docs/state.md: `keyed` and `indexed` values of the game, `setup.names`, `setup.key` and `event.key`.
const imports = `import { definePackage, defineGame, deviceClass, event, setup, all, Flag, Latest, Sum, Max, keyed, indexed, number } from ${JSON.stringify(fileURLToPath(new URL("../../games/authoring.js", import.meta.url)))};\n`;

const authoring = fileURLToPath(new URL("../../games/authoring.d.ts", import.meta.url));

type Built = { errors: string[]; games: readonly GameModel[] };
async function build(source: string): Promise<Built> {
  const dir = await mkdtemp(join(tmpdir(), "tet-keyed-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "game.ts"), imports + source);
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: {
      strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true,
    }, include: ["game.ts"] }));
    const result = await buildGame(join(dir, "tsconfig.json"), join(dir, "out"), { resourceLimit: 10_000_000 });
    const errors = result.diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error)
      .map(item => ts.flattenDiagnosticMessageText(item.messageText, "\n"));
    if (errors.length) return { errors, games: [] };
    const { program } = loadProject(join(dir, "tsconfig.json"));
    return { errors, games: readDeviceClasses(await runGameDefinition(program!, [authoring]), []) ?? [] };
  } finally { await rm(dir, { recursive: true, force: true }); }
}

/** The flag race with `names` as its team names, `root` its root and `line` one more line of the player. */
const race = (names: string, line = "", root = "partial") => `const teamNames = ${names};
export const game = defineGame({ state: {
  local: { open: number({ min: 0, max: 1 }, 1) },
  global: { teams: keyed({ points: Sum() }, teamNames), bases: indexed({ taken: Flag() }, { count: 4 }) },
} });
const { teams, bases } = game.state.global;
export const claim = game.request("claim", { team: event.key(teamNames) });
game.on(claim, game.state.local.open.set(0))
  .precondition(all(game.state.local.open.atLeast(1), teams.get(claim.data.team).points.atLeast(10)));
export const player = deviceClass({ name: "player", params: { team: setup.key(teamNames) },
  state: { local: { n: number({ min: 0, max: 9 }, 0) } } });
player.on("score", teams.get(player.params.team).points.add(1));
player.on("take", bases.get(2).taken.raise());
player.on("claim", claim.send({ team: player.params.team }));
${line}
export default definePackage({ root: "${root}", classes: [player] });
`;
const fixed = `["red", "blue"] as const`;
const fromSetup = "setup.names({ min: 2, max: 8 })";

const builds = async (source: string) => {
  const built = await build(source);
  assert.deepEqual(built.errors, []);
  return built;
};
const refused = async (source: string, message: RegExp) => {
  const { errors } = await build(source);
  assert.match(errors.join("\n"), message);
};

test("an entry is read by a setup.key param, by a name of the list and by a literal index", async () => {
  await builds(race(fixed, `player.on("red", teams.red.points.add(1));
player.on("blue", teams.get("blue").points.add(1));`));
  await builds(race(fromSetup, `player.on("second", teams.get(teamNames[1]).points.add(1));`));
});

test("under a partial root each field of a keyed or indexed value is one LVar with an entry a slot", async () => {
  const { games } = await builds(race(fromSetup));
  const root = games.find(item => item.classInfo?.name === "game")!;
  const targets = root.targets.map(item => [item.name, item.kind, item.slots]);
  assert.deepEqual(targets.filter(([name]) => name === "teams.points" || name === "bases.taken"),
    [["bases.taken", "flag", 4], ["teams.points", "counter", 8]]);
  const names = root.fields.find(item => item.name === "teamNames");
  assert.equal(names, undefined, "a list of names is no field");
});

test("under a full root an entry's field is kept as the same field on its own: grow-only Sums are LVars", async () => {
  // docs/state.md#entries: keyed and indexed are a field for each entry, kept as that field declared alone would be.
  const game = (values: string, line = "") => `export const game = defineGame({ state: { global: { ${values} } } });
export const player = deviceClass({ name: "player", params: { team: setup.number({ min: 0, max: 1 }) } });
const v = game.state.global;
LINE
${line}
export default definePackage({ root: "full", classes: [player] });
`;
  const indexedTeams = game("teams: indexed({ points: Sum() }, { count: 2 })").replace("LINE",
    `player.on("score", v.teams.get(player.params.team).points.add(1));
player.on("enough", v.teams.get(0).points.add(1)).precondition(v.teams.get(1).points.atLeast(3));`);
  const plain = game("red: Sum(), blue: Sum()").replace("LINE", `player.on("score", v.red.add(1));
player.on("other", v.blue.add(1));
player.on("enough", v.red.add(1)).precondition(v.blue.atLeast(3));`);
  const kept = async (source: string) => {
    const { games } = await builds(source);
    const root = games.find(item => item.classInfo?.name === "game")!;
    return { targets: root.targets.map(item => [item.name, item.kind, item.slots ?? 1]), shared: root.package?.shared?.map(item => item.name) ?? [] };
  };
  assert.deepEqual(await kept(indexedTeams), { targets: [["teams.points", "counter", 2]], shared: [] });
  assert.deepEqual(await kept(plain), { targets: [["blue", "counter", 1], ["red", "counter", 1]], shared: [] });

  // A use that makes a field on its own shared, atMost here, makes every entry of the field shared.
  const forced = await kept(indexedTeams.replace("atLeast(3)", "atMost(3)"));
  assert.deepEqual(forced, { targets: [], shared: ["teams.0.points", "teams.1.points"] });
  const keyedForced = await builds(`const teamNames = ["red", "blue"] as const;
export const game = defineGame({ state: {
  global: { teams: keyed({ points: Sum() }, teamNames), bases: indexed({ taken: Flag() }, { count: 4 }) },
} });
export const player = deviceClass({ name: "player", params: { team: setup.key(teamNames) } });
player.on("score", game.state.global.teams.get(player.params.team).points.add(1)).precondition(game.state.global.teams.red.points.atMost(9));
player.on("take", game.state.global.bases.get(3).taken.raise());
export default definePackage({ root: "full", classes: [player] });
`);
  const root = keyedForced.games.find(item => item.classInfo?.name === "game")!;
  assert.deepEqual(root.package?.shared?.filter(item => item.nested).map(item => item.name), ["teams.red.points", "teams.blue.points"]);
  assert.deepEqual(root.targets.map(item => [item.name, item.slots]), [["bases.taken", 4]]);
});

test("the names table labels each entry of a keyed LVar by its name", async () => {
  const dir = await mkdtemp(join(tmpdir(), "tet-keyed-names-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "game.ts"), imports + race(fixed));
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: {
      strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true,
    }, include: ["game.ts"] }));
    const result = await buildGame(join(dir, "tsconfig.json"), join(dir, "out"), { resourceLimit: 10_000_000 });
    const names = await readFile(result.namesFile!, "utf8");
    const value = names.match(/^value (\d+) (\d+) teams\.points$/m);
    assert.ok(value, names);
    assert.deepEqual([...names.matchAll(new RegExp(`^label ${value[1]} ${value[2]} .*$`, "gm"))].map(match => match[0]),
      [`label ${value[1]} ${value[2]} 0 red`, `label ${value[1]} ${value[2]} 1 blue`]);
  } finally { await rm(dir, { recursive: true, force: true }); }
});

test("a game has at most 177 values of the game: the root's answer carries them in one frame", async () => {
  const game = (count: number) => `export const game = defineGame({ state: {
  global: { grid: indexed({ ${Array.from({ length: 12 }, (_, i) => `f${i}: Latest({ min: 0, max: 9 })`).join(", ")} }, { count: ${count} }) },
} });
export const player = deviceClass({ name: "player" });
player.on("score", game.state.global.grid.get(0).f0.set(1));
export default definePackage({ root: "full", classes: [player] });
`;
  await builds(game(14));
  await refused(game(15), /at most 177 values of the game/);
});

test("the build refuses a name past the fewest the setup gives, and an index past the count", async () => {
  await refused(race(fromSetup, `player.on("sixth", teams.get(teamNames[5]).points.add(1));`),
    /teamNames\[5\] may be no name: a setup may have only 2 names/);
  await refused(race(fixed, `player.on("far", bases.get(7).taken.raise());`), /"bases" has only 4 entries: get\(7\) is past them/);
});

test("TypeScript refuses comparing or adding to a key, a fixed name the setup gives, an unknown name and brackets", async () => {
  await refused(race(fromSetup, `player.on("red", teams.get("red").points.add(1));`), /not assignable/);
  await refused(race(fixed, `player.on("green", teams.get("green").points.add(1));`), /not assignable/);
  await refused(race(fixed, `const odd = player.params.team === "red";`), /This comparison appears to be unintentional|no overlap/);
  await refused(race(fixed, `const next = player.params.team + 1;`), /Operator '\+' cannot be applied|not assignable|cannot be applied/);
  await refused(race(fixed, `player.on("x", teams[0].points.add(1));`), /Property '0' does not exist|has no index signature|implicitly has an 'any' type/);
});

test("a param of another range, or of another list, picks no entry", async () => {
  await refused(race(fixed, `const other = deviceClass({ name: "other", params: { team: setup.number({ min: 0, max: 5 }) } });
other.on("score", teams.get(other.params.team as never).points.add(1));`).replace("classes: [player]", "classes: [player, other]"),
    /An entry of "teams" is read by/);
});

test("keyed and indexed live only in the game's global state, at most 16 entries, and are never set whole", async () => {
  await refused(`export const game = defineGame({ state: { local: { teams: keyed({ points: Sum() }, ["a", "b"]) } } });
export const p = deviceClass({ name: "p" });
export default definePackage({ classes: [p] });
`, /Only the game's global state holds keyed values|not assignable/);
  await refused(`export const game = defineGame({ state: { global: { bases: indexed({ taken: Flag() }, { count: 17 }) } } });
export const p = deviceClass({ name: "p" });
export default definePackage({ classes: [p] });
`, /count of indexed/);
  await refused(race(fixed, `player.on("x", teams.red.set(0));`), /Property 'set' does not exist/);
  await refused(race(fixed, `player.on("x", teams.set(0));`), /Property 'set' does not exist/);
});

test("a count from the setup reserves room for the most and reads only below the fewest", async () => {
  const source = `const teamCount = setup.number({ min: 2, max: 8 });
export const game = defineGame({ params: { teamCount }, state: { global: { bases: indexed({ taken: Max({ min: 0, max: 9 }) }, { count: teamCount }) } } });
export const player = deviceClass({ name: "player" });
player.on("first", game.state.global.bases.get(1).taken.max(3));
LINE
export default definePackage({ root: "partial", classes: [player] });
`;
  const { games } = await builds(source.replace("LINE", ""));
  assert.equal(games.find(item => item.classInfo?.name === "game")!.targets.find(item => item.name === "bases.taken")!.slots, 8);
  await refused(source.replace("LINE", `player.on("third", game.state.global.bases.get(2).taken.max(3));`),
    /"bases" may have only 2 entries: get\(2\) is past them/);
});

test("setup.names is a game-wide setup key, and setup.key and event.key range over its names", async () => {
  const { games } = await builds(race(fromSetup));
  const root = games.find(item => item.classInfo?.name === "game")!;
  const keys = root.package?.keys ?? [];
  const names = keys.find(item => item.name === "teamNames");
  assert.ok(names);
  assert.deepEqual([names.kind, names.source, names.min, names.max], ["names", "game", 2, 8]);
  const team = games.find(item => item.classInfo?.name === "player")!.fields.find(item => item.name === "team")!;
  assert.deepEqual([team.min, team.max, team.names], [0, 7, "teamNames"]);
});
