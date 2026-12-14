import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { buildGame } from "../analysis/game-build.js";
import type { GameModel } from "../analysis/game-model.js";
import { formatVersion } from "../analysis/format.js";
import { frameProblems } from "../analysis/partial-frames.js";
import { formatDiagnostic } from "../analysis/project.js";

// A game with a full root is built for LocalPlay: classes with global fields (docs/storage.md).
const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));

/** The build's errors, its package bytes and class `logic`'s generated code. */
async function build(source: string, logic = 1, global = "lights: Max({ min: 0, max: 1 }, 1)") {
  const dir = await mkdtemp(join(tmpdir(), "tet-split-build-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: {
      strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true,
    }, include: ["game.ts"] }));
    await writeFile(join(dir, "game.ts"), `
      import { definePackage, defineGame, deviceClass, event, observe, transaction, all, sequence, seconds, Max, Flag, Sum, Bounded, number } from ${JSON.stringify(authoring)};
      export const game = defineGame({ state: { global: { ${global} } } });
      export const player = deviceClass({ name: "player", state: {
        local: { ecto: number({ min: 0, max: 100 }, 0) },
        neighborhood: { open: number({ min: 0, max: 1 }, 1) },
        global: {
          score: number({ min: 0, max: 1000 }, 0),
          late: number({ min: 0, max: 1000 }, 0),
        },
      } });
      ${source}
    `);
    const out = join(dir, "out");
    const result = await buildGame(join(dir, "tsconfig.json"), out, { resourceLimit: 0 });
    const errors = result.diagnostics.filter(item => item.category === 1).map(item => formatDiagnostic(item)).join("");
    const bytes = result.files.length ? await readFile(join(out, "package.bin")) : undefined;
    const code = result.files.length ? await readFile(join(out, `class-${logic}.js`), "utf8") : "";
    return { errors, bytes, logic: code, files: result.files.map(file => file.slice(out.length + 1)) };
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
}

// magic, u16 format version, u16 name length, name, u32 revision, the pause byte, then the root byte.
const header = (bytes: Buffer) => {
  const at = 1 + 2 + 2 + bytes.readUInt16LE(3) + 4;
  return { format: bytes.readUInt16LE(1), root: bytes[at + 1] };
};

const bust = `const seen = player.input("bust", { lights: observe.global(game.state.global.lights) });
  player.on(seen, sequence(player.state.local.ecto.add(1), player.state.global.score.add(1))).precondition(seen.lights.atLeast(1));`;

test("the default mode builds classes with global fields and a global read, and refuses a merge action", async () => {
  const split = await build(`${bust}
    export default definePackage({ root: "full", classes: [player] });`);
  assert.equal(split.errors, "");
  assert.deepEqual(header(split.bytes!), { format: formatVersion, root: 1 });
  assert.match(split.logic, new RegExp(`api\\.configure\\(true, 1, ${formatVersion}\\);`));
  // Fields by name: ecto 0, late 1, open 2, score 3. The game's lights recorded as kind 8; score global (scope 3) in
  // the state.
  assert.match(split.logic, /api\.observe\(1, 1, 0, 1, 8, 0, 0, 0\);/);
  assert.match(split.logic, /api\.field\(\[3,0,1000,0,0,0,65540,0,0,3,2,4\]\);/);
  const flat = split.logic.replace(/\s+/g, "");
  assert.ok(flat.includes("if(phase===0)returnn.capture(1,0)>=1;n.add(0,1);n.add(3,1);returntrue;"), split.logic);

  // Each device is the only writer of its fields: nothing judges the bust again, so it takes no merge action.
  const merged = await build(`${bust.replace("));", "), player.state.global.late.add(1));")}
    export default definePackage({ root: "full", classes: [player] });`);
  assert.match(merged.errors, /GAME1003: The merge of event "bust" would never run: only tests of values of the game are checked again later/);

  // Under "liveCorrections" too: the classes are of the format version, and a merge runs only for a test of a value of the game.
  const always = await build(`player.on("bust", player.state.local.ecto.add(1)).precondition(player.state.local.ecto.atMost(9), player.state.local.ecto.add(1));
    export default definePackage({ root: "full", corrections: "liveCorrections", classes: [player] });`);
  assert.match(always.errors, /GAME1003: The merge of event "bust" would never run/);
});

// docs/full-root.md, live corrections: an event with a merge, and its merge, may change the class's own fields.
const grab = `player.on("grab", [player.state.local.ecto.set(1), game.state.global.orb.raise()])
    .precondition(game.state.global.orb.atMost(0), [player.state.local.ecto.set(0)], "auto");`;
const field = "orb: Flag(), taps: Sum(), medkits: Bounded({ min: 0, max: 10 }, 10)";

test("under liveCorrections a merge may change the class's own fields, which the generated merge writes", async () => {
  const live = await build(`${grab}
    export default definePackage({ root: "full", corrections: "liveCorrections", classes: [player] });`, 1, field);
  assert.equal(live.errors, "");
  assert.deepEqual(header(live.bytes!), { format: formatVersion, root: 1 });
  // The pause byte: corrections 2 in bits 1–2.
  const at = 1 + 2 + 2 + live.bytes!.readUInt16LE(3) + 4;
  assert.equal(live.bytes![at] >> 1, 2);
  // The merge, a handler entry after the events: ecto is field 0.
  assert.match(live.logic, /api\.merge\(1, \d+, 0\);/);
  assert.match(live.logic, /n\.set\(0, 0\);\s*return true;/);

  const paused = await build(`${grab}
    export default definePackage({ root: "full", classes: [player] });`, 1, field);
  assert.match(paused.errors, /The action of event "grab" also changes the player's own state, which a merge cannot take back yet/);
  const merge = await build(`player.on("grab", game.state.global.orb.raise())
    .precondition(game.state.global.orb.atMost(0), [player.state.local.ecto.set(0)], "auto");
    export default definePackage({ root: "full", classes: [player] });`, 1, field);
  assert.match(merge.errors, /The merge of event "grab" changes the player's own state, which is not supported yet/);

  // Still not a JS callback, nor an amount of the device's own state.
  const amount = await build(`player.on("grab", [player.state.local.ecto.set(1), game.state.global.orb.raise()])
    .precondition(game.state.global.orb.atMost(0), [player.state.local.ecto.set(player.state.global.score)]);
    export default definePackage({ root: "full", corrections: "liveCorrections", classes: [player] });`, 1, field);
  assert.match(amount.errors, /An amount in the merge of event "grab" is the player's own state/);
});

test("under liveCorrections a game has shared values of every kind, counts of devices and invariants", async () => {
  const live = await build(`${grab}
    player.on("step", [player.state.local.ecto.add(1), game.state.global.taps.add(1)]);
    player.on("heal", game.state.global.medkits.subtract(1)).precondition(game.state.global.medkits.atLeast(1));
    player.on("ready", player.state.global.late.set(1))
      .precondition(player.all.where(player.state.global.late.atLeast(1)).count().atMost(1));
    player.invariant("ecto at most 100", state => state.ecto <= 100);
    export default definePackage({ root: "full", corrections: "liveCorrections", classes: [player] });`, 1, field);
  assert.equal(live.errors, "");
  assert.ok(live.files?.includes("invariants.js"), live.files?.join());
});

test("transactions build under either setting of corrections", async () => {
  // A player gives a ghost nearby ectoplasm.
  const source = (options: string) => `
    export const ghost = deviceClass({ name: "ghost", state: { local: { soul: number({ min: 0, max: 5 }, 5) } } });
    const near = ghost.near;
    player.on("give", transaction({ onPart: "assumeFailed", giveUpAfter: seconds(30) })
      .request(player.state.local.ecto.subtract(1)).response(ghost.state.local.soul.add(1))).precondition(all(near, player.state.local.ecto.atLeast(1)));
    export default definePackage({ root: "full", classes: [player, ghost]${options} });`;
  // Classes are coded by name: ghost 1, player 2, the game 3; the player initiates against class index 0, the ghost.
  const split = await build(source(""), 2);
  assert.equal(split.errors, "");
  assert.match(split.logic, /api\.transaction\(1, 1, 2, 30000, 0, "give"\);/);
  assert.ok(!split.logic.includes("phase === 2"), split.logic);

  // Its rules write local fields only.
  const global = await build(source("").replace(".request(player.state.local.ecto.subtract(1))", ".request([player.state.local.ecto.subtract(1), player.state.global.score.add(1)])"));
  assert.match(global.errors, /A transaction's rules write local fields only/);

  const always = await build(source(`, corrections: "liveCorrections"`), 2);
  assert.equal(always.errors, "");
  assert.match(always.logic, /api\.transaction\(1, 1, 2, 30000, 0, "give"\);/);
});

test("every journal record fits one uplink event, 1,427 bytes (GAME1013)", () => {
  // An event's values at 4 bytes each after the E record's kind, session clock and code bytes, through a model: no event of today's
  // limits (64 capture elements) reaches the bound, which follows the uplink frame, not the event limits.
  const values = (n: number) => Array.from({ length: n }, (_, i) => ({ name: `v${i}`, code: i + 1, min: 0, max: 0xffff_ffff,
    count: 1, payloadWord: i + 1 }));
  const game = (n: number): GameModel => ({ classInfo: { name: "player", code: 1, root: false }, fields: [], targets: [],
    predicates: [], operations: [{ name: "tell", predicate: 0, apply: [], reconcile: [], captures: values(n) }] });
  assert.deepEqual(frameProblems([game(355)], "full"), []);
  assert.deepEqual(frameProblems([game(356)], "full").map(item => item.message), [
    "Event player.tell in its journal record may take 1430 bytes (6 fixed + 1424 for inputs, recorded reads and game time); " +
    "one uplink event holds 1427."]);
  // Kept on the device alone, as under a partial root, it needs only fit a datagram.
  assert.deepEqual(frameProblems([game(356)], "partial"), []);
});
