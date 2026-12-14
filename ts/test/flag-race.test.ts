import assert from "node:assert/strict";
import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { basename, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { formatVersion } from "../analysis/format.js";
import { buildGame } from "../analysis/game-build.js";
import { formatDiagnostic } from "../analysis/project.js";
import ts from "typescript";

// An example game with a partial root (ts/games/flag-race/README.md; test/flag_race_schwi_tests.cpp plays it): a partial-root package of
// the format version whose game the root plays, with `generic` device adapters for host tests, `semaphore`
// device adapters for the bench, a `logic` one for the player, built for both Logic boards,
// and a `robodeck` one.
const project = fileURLToPath(new URL("../../games/flag-race/tsconfig.json", import.meta.url));

test("flag-race builds as a partial-root package of the format version: a claim request, a root event, and reactions to both timeline events", async () => {
  const dir = await mkdtemp(join(tmpdir(), "tet-flag-race-"));
  try {
    const result = await buildGame(project, dir);
    // Compare messages, never the diagnostics themselves.
    assert.deepEqual(result.diagnostics.filter(item => item.category === 1).map(item => formatDiagnostic(item)), []);
    assert.deepEqual(result.files.map(file => basename(file)).sort(), ["adapter-game-generic.js", "adapter-game-semaphore.js", "adapter-player-generic.js",
      "adapter-player-logic-v2.0.js", "adapter-player-logic-v2.1.js", "adapter-player-robodeck.js", "adapter-player-semaphore.js", "class-1.js",
      "class-2.js", "package.bin", "setup-1.json"]);

    // Header: 'G', the format version, name, revision, the pause byte, partial root.
    const bytes = Buffer.from(await readFile(join(dir, "package.bin")));
    const name = "flag-race";
    assert.equal(bytes[0], 0x47);
    assert.equal(bytes.readUInt16LE(1), formatVersion);
    assert.equal(bytes.subarray(5, 5 + name.length).toString(), name);
    const header = 1 + 2 + 2 + name.length + 4;
    assert.deepEqual([...bytes.subarray(header, header + 2)], [0, 0]);

    // Classes in name order: player 1, game 2; timeline events bonus 1, won 2. The player's claim reads its team's
    // points as a threshold and sends the request; a score records what it heard of the carriers and adds a point.
    const player = await readFile(join(dir, "class-1.js"), "utf8");
    const game = await readFile(join(dir, "class-2.js"), "utf8");
    assert.match(player, /if \(phase === 0\) return n\.lvar\(0, n\.read\(0\)\) >= 10;\n\s*n\.request\(1, \[n\.read\(0\)\]\);/);
    assert.match(player, /api\.observe\(3, 1, 0, 4294967295, 3, 65539, 0, 2\);/);
    assert.match(player, /n\.contribute\(0, n\.read\(0\), 1\);/);
    assert.match(player, /api\.on\(4, 2\);/);
    assert.match(player, /api\.on\(5, 1\);/);

    // The claim rule: first to arrive while open with 10 points wins, once. The organizer's award is a root event that
    // contributes to the LVar and pushes a timeline event the award's number.
    assert.match(game, /api\.rule\(2, 1\);/);
    assert.match(game, /return n\.read\(1\) >= 1 && n\.lvar\(0, n\.capture\(1, 0\)\) >= 10;\n\s*n\.set\(1, 0\);\n\s*n\.pushTimelineEvent\(2, \[n\.capture\(1, 0\)\]\);/);
    assert.match(game, /n\.add\(0, 1\);\n\s*n\.contribute\(0, n\.capture\(1, 0\), 5\);\n\s*n\.pushTimelineEvent\(1, \[n\.read\(0\), n\.capture\(1, 0\)\]\);/);

    // The console's two inputs on both classes, with JSON output for bench scripts.
    for (const adapter of ["adapter-player-semaphore.js", "adapter-game-semaphore.js"]) {
      const code = await readFile(join(dir, adapter), "utf8");
      assert.match(code, /tap: function/);
      assert.match(code, /light: function/);
      assert.match(code, /JSON\.stringify/);
    }

    // The Logic board's two middle buttons, and a colour for each of its strips.
    // The family `logic` names one file for both boards: the same adapter for each.
    const logic = await readFile(join(dir, "adapter-player-logic-v2.0.js"), "utf8");
    assert.equal(await readFile(join(dir, "adapter-player-logic-v2.1.js"), "utf8"), logic);
    assert.match(logic, /left_enter_pressed: function/);
    assert.match(logic, /right_enter_pressed: function/);
    assert.match(logic, /api\.status\.fill\(team\)/);
    assert.match(logic, /api\.display\.set\(x, y, team\)/);

    // The RoboDeck's BOOT and the D-pad's up, and its panel's rectangles.
    const deck = await readFile(join(dir, "adapter-player-robodeck.js"), "utf8");
    assert.match(deck, /boot: function/);
    assert.match(deck, /up_pressed: function/);
    assert.match(deck, /api\.panel\.rect\(0, 0, 64, 6, team\)/);
  } finally { await rm(dir, { recursive: true, force: true }); }
});

// The RoboDeck's adapter has a colour for each of the setup's up to eight teams, the Logic board's: for every team and
// winner, a render draws its colour on the panel.
test("flag-race's RoboDeck adapter draws each of eight teams and winners in the Logic board's colour", async () => {
  const games = fileURLToPath(new URL("../../games/flag-race/", import.meta.url));
  const source = (name: string) => readFile(join(games, name), "utf8");
  const colours = (text: string) => /const colours = (\[[^;]*\]);/.exec(text)![1];
  const deckSource = await source("player-robodeck.ts");
  assert.equal(colours(deckSource), colours(await source("player-logic.ts")));

  const module = (text: string) => "data:text/javascript," + encodeURIComponent(
    ts.transpileModule(text, { compilerOptions: { target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.ESNext } }).outputText);
  const authoring = module("export const defineAdapter = make => { globalThis.flagRaceDeck = make; };");
  await import(module(deckSource.replace('"../authoring.js"', JSON.stringify(authoring))));
  const make = (globalThis as any).flagRaceDeck;
  const list = new Function(`return ${colours(deckSource)};`)() as number[];
  const value = (n: number | boolean) => ({ get: () => n });
  // The panel calls of one render, as `name(arguments)`.
  const drawn = (adapter: any) => {
    const calls: string[] = [];
    const panel = Object.fromEntries(["set", "rect", "fill"].map(name => [name, (...args: number[]) => { calls.push(`${name}(${args})`); }]));
    adapter.render({ kind: "changed" }, { panel, text() {} }, {}, 0);
    return calls;
  };

  for (let team = 0; team < 8; team++) {
    const playing = make({ params: { team: value(team) }, paused: value(false),
      state: { local: { finished: value(0), winner: value(0) }, neighborhood: { carrying: value(1) } } });
    assert.deepEqual(drawn(playing), ["fill(0)", `rect(0,0,64,6,${list[team]})`, `rect(14,14,4,44,${0xffffff})`,
      `rect(18,14,32,20,${list[team]})`], `team ${team}`);
    const won = make({ params: { team: value(0) }, paused: value(false),
      state: { local: { finished: value(1), winner: value(team) }, neighborhood: { carrying: value(0) } } });
    assert.deepEqual(drawn(won), [`fill(${list[team]})`], `winner ${team}`);
  }
});
