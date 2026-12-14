import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { runInNewContext } from "node:vm";
import ts from "typescript";
import { adapterGame } from "../analysis/adapter-core.js";
import { buildGame } from "../analysis/game-build.js";

// The device's full state in a device adapter (docs/screens.md): `game.state` in the groups and with the names of the
// rules, typed; the game's values in `global` once the adapter names the game; entries by place, name and fixed name,
// and `entries()` with the setup's names; a `setup.key` param's name; and only what the adapter reads in its tables.
const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));

const game = (classGlobal = "score") => `import { definePackage, defineGame, deviceClass, setup, indexed, keyed, number, Bounded, Flag, Sum } from ${
  JSON.stringify(authoring)};
const teamNames = setup.names({ min: 2, max: 4 });
export const game = defineGame({ state: {
  local: { open: number({ min: 0, max: 1 }, 1) },
  global: {
    hp: Bounded({ min: 0, max: 1000 }, 900),
    teams: keyed({ points: Sum(), level: Bounded({ min: 0, max: 9 }, 0) }, teamNames),
    colours: keyed({ taken: Flag() }, ["red", "blue"] as const),
    bases: indexed({ taken: Flag() }, { count: 3 }),
  },
} });
const { hp, teams, colours, bases } = game.state.global;
export const player = deviceClass({ name: "player",
  params: { team: setup.key(teamNames), speed: setup.number({ min: 0, max: 9 }) },
  state: {
    local: { n: number({ min: 0, max: 9 }, 0), unread: number({ min: 0, max: 9 }, 0), done: Flag() },
    neighborhood: { near: number({ min: 0, max: 1 }, 0) },
    global: { ${classGlobal}: number({ min: 0, max: 99 }, 0) },
  } });
player.on("score", [teams.get(player.params.team).points.add(1), teams.get(player.params.team).level.add(1)]);
player.on("take", [bases.get(2).taken.raise(), colours.blue.taken.raise()]);
player.on("hit", hp.subtract(1));
export default definePackage({ root: "full", classes: [player], adapters: { player: { generic: "./view.ts" } } });
`;

/** The player's adapter: its render shows `shown`, joined by spaces. */
const view = (shown: string, adapter = "[typeof player, typeof game]") => `import { defineAdapter } from ${JSON.stringify(authoring)};
import type { player, game } from "./game.js";
defineAdapter<${adapter}>(game => ({
  on: { score: () => game.events.score() },
  render(_event, api) {
    const { local, neighborhood, global } = game.state;
    api.text([${shown}].join(" "));
  },
}));
`;

async function build(source: string, adapter: string) {
  const dir = await mkdtemp(join(tmpdir(), "tet-adapter-state-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({
      compilerOptions: { strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true }, include: ["game.ts"],
    }));
    await writeFile(join(dir, "game.ts"), source);
    await writeFile(join(dir, "view.ts"), adapter);
    const result = await buildGame(join(dir, "tsconfig.json"), join(dir, "out"), { resourceLimit: 0 });
    const errors = result.diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error)
      .map(item => ts.flattenDiagnosticMessageText(item.messageText, "\n"));
    const file = result.files.find(name => name.endsWith("adapter-player-generic.js"));
    return { errors, code: file ? await readFile(file, "utf8") : "" };
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
}

/**
 * What the adapter in `code` renders, on a device whose field `i` holds `i`, LVar `t` at slot `s` holds `100 t + s`,
 * shared value `i` holds `1000 + i`, and whose setup names list `list` Foxes, Owls and Bears; and its table's lines.
 */
function rendered(code: string, names: readonly string[] = ["Foxes", "Owls", "Bears"]) {
  const table = JSON.parse(code.match(/var __tetClass = (.*);/m)![1]) as string;
  let render: (event: object, api: object) => void = () => {};
  let shown = "";
  runInNewContext(code, { __mjaculusModules: { "tet-bayou": {
    game: (text: string) => adapterGame(text, {
      read: (at: number, kind?: number) => kind === 5 ? 1000 + at : at, lvar: (index, slot) => 100 * index + slot,
      gameTime: () => 0, names: () => names,
    }),
    adapter: () => {}, renderer: (fn: typeof render) => { render = fn; },
  } } });
  render({ kind: "changed" }, { text: (text: string) => { shown = text; } });
  return { shown, lines: table.split("\n").map(line => line.split("\t")) };
}

const at = (lines: string[][], ...words: string[]) => {
  const line = lines.find(item => words.every((word, i) => item[i] === word));
  assert.ok(line, `a table line ${words.join(" ")}`);
  return Number(line[words.length]);
};

test("an adapter reads each group of the class, the game's values and params, typed as the rules declare them", async () => {
  const { errors, code } = await build(game(), view(
    "local.n.get(), local.done.get(), neighborhood.near.get(), global.score.get(), global.hp.get(), game.params.speed.get()"));
  assert.deepEqual(errors, []);
  const { shown, lines } = rendered(code);
  assert.equal(shown, [at(lines, "local", "n"), at(lines, "local", "done") !== 0, at(lines, "neighborhood", "near"),
    at(lines, "global", "score"), 1000 + at(lines, "global", "hp"), at(lines, "params", "speed")].join(" "));
  // A Flag of the class's own reads as a boolean (kind 1); a value of the game kept as a shared value by its slot (5).
  assert.deepEqual(lines.find(line => line[1] === "done")!.slice(3), ["1"]);
  assert.deepEqual(lines.find(line => line[1] === "hp")!.slice(3), ["5"]);
  // Only what it reads: no unread field, no event it never makes, no entries.
  assert.deepEqual(lines.filter(line => ["unread", "take", "hit", "teams", "team"].includes(line[1])), []);
});

test("entries read by place, by name and by fixed name, and entries() lists them with the setup's names", async () => {
  const { errors, code } = await build(game(), view([
    "global.teams.entries().map(t => t.name + '#' + t.index + '=' + t.value.points.get() + '/' + t.value.level.get()).join(',')",
    "global.teams.get(1).points.get()", "global.teams.get('Bears').level.get()",
    "global.colours.blue.taken.get()", "global.colours.get('red').taken.get()", "global.colours.entries().map(c => c.name).join('+')",
    "global.bases.get(2).taken.get()", "global.bases.entries().map(b => b.name).join('+')",
    "game.params.team.get()", "game.params.team.name()",
  ].join(", ")));
  assert.deepEqual(errors, []);
  const { shown, lines } = rendered(code);
  // Points, a Sum no rule of the game changes, is an LVar a slot an entry; level, a Bounded, a shared value an entry.
  const points = at(lines, "entry", "teams", "points"), level = at(lines, "entry", "teams", "level");
  assert.equal(lines.find(line => line[0] === "entry" && line[2] === "level")![4], "5");
  const taken = at(lines, "entry", "colours", "taken"), base = at(lines, "entry", "bases", "taken");
  const team = at(lines, "params", "team");
  assert.equal(shown, [
    ["Foxes", "Owls", "Bears"].map((name, i) => `${name}#${i}=${100 * points + i}/${1000 + level + i}`).join(","),
    100 * points + 1, 1000 + level + 2, true, 100 * taken !== 0, "red+blue", true, "0+1+2",
    team, ["Foxes", "Owls", "Bears"][team],
  ].join(" "));
  // The setup's list by its setup key, for the entries and the param alike; a fixed name the code writes out is named,
  // as a property: blue, and red, a word of the code too.
  const list = lines.find(line => line[0] === "entries" && line[1] === "teams")!;
  assert.equal(list[2], "4");
  assert.equal(lines.find(line => line[0] === "params" && line[1] === "team")![4], list[3]);
  assert.deepEqual(lines.find(line => line[0] === "entries" && line[1] === "colours")!.slice(2), ["2", "0", "red", "blue"]);
  assert.deepEqual(lines.filter(line => line[0] === "named").map(line => line.slice(1)), [["colours", "red"], ["colours", "blue"]]);
  // A Flag of the game reads as a boolean, as the class's own: an LVar's (4) here, a shared value's (6) otherwise.
  assert.equal(lines.find(line => line[0] === "entry" && line[1] === "bases")![4], "4");
  assert.equal(adapterGame("global\tlit\t2\t6\nglobal\tdark\t3\t6", { read: at => at === 2 ? 1 : 0, gameTime: () => 0 })
    .state.global.lit.get(), true);
});

test("an entry past the setup's names, or of a name it lacks, stops the render", async () => {
  const { errors, code } = await build(game(), view("global.teams.get(1).points.get()"));
  assert.deepEqual(errors, []);
  assert.doesNotThrow(() => rendered(code));
  assert.throws(() => rendered(code, ["Foxes"]), /No entry 1/);
  // The build's render check has no setup: it renders with the names the code reads entries by, so this one builds.
  const named = await build(game(), view("global.teams.get('Wolves').points.get()"));
  assert.deepEqual(named.errors, []);
  assert.throws(() => rendered(named.code), /No entry Wolves/);
});

test("a name the code computes is refused at build, unless each name it can be is written out", async () => {
  const refused = async (shown: string, prelude = "") => {
    const { errors } = await build(game(), view(shown).replace("const { local", `${prelude}\n    const { local`));
    assert.ok(errors.some(error => /only by names its code writes out/.test(error)), `${shown}: ${errors.join("; ")}`);
  };
  await refused("local[key].get()", "const key = String(game.params.speed.get()) as \"n\";");
  await refused("global[key].get()", "const key = Object.keys(game.state.global)[0] as \"hp\" | \"score\";");
  await refused("game.params[key].get()", "const key = Object.keys(game.params)[0] as \"speed\" | \"team\";");
  await refused("global.colours[colour].taken.get()", "const colour = Object.keys(game.state.global.colours)[0] as \"red\" | \"blue\";");
  await refused("game.scheduled(name).get()", "const name = String(1);");
  // Each name it can be is written out: listed, so it reads.
  const { errors, code } = await build(game(), view("local[key].get()",).replace("const { local",
    "const key = [\"n\", \"done\"][0] as \"n\" | \"done\";\n    const { local"));
  assert.deepEqual(errors, []);
  const { shown, lines } = rendered(code);
  assert.equal(shown, String(at(lines, "local", "n")));
});

test("the build refuses a read the declaration lacks, and the game's values unless the adapter names the game", async () => {
  const refused = async (shown: string, message: RegExp, adapter?: string) => {
    const { errors } = await build(game(), view(shown, adapter));
    assert.ok(errors.some(error => message.test(error)), `${shown}: ${errors.join("; ")}`);
  };
  await refused("local.near.get()", /Property 'near' does not exist/);
  await refused("global.ph.get()", /Property 'ph' does not exist/);
  await refused("global.colours.get('green').taken.get()", /'"green"' is not assignable/);
  await refused("global.colours.green.taken.get()", /Property 'green' does not exist/);
  await refused("global.hp.get()", /Property 'hp' does not exist/, "typeof player");
  await refused("game.params.speed.name()", /Property 'name' does not exist/);
  // A class's global field and a value of the game of one name: the adapter could not tell them apart.
  const { errors } = await build(game("hp"), view("global.hp.get()"));
  assert.ok(errors.some(error => /has a global field "hp", and the game a value "hp"/.test(error)), errors.join("; "));
});
