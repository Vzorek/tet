import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { buildNativeGame } from "../analysis/native-game.js";
import type { NativeGame } from "../analysis/native-model.js";
import { frameProblems } from "../analysis/partial-frames.js";
import { formatDiagnostic } from "../analysis/project.js";

// A game with a full root in the default mode is built for LocalPlay: ABI 2 classes with global fields (tet/docs/neighborhood-interactions.md#the-device-records-and-the-outbox).
const authoring = fileURLToPath(new URL("../../native/authoring.js", import.meta.url));

/** The build's errors, its package bytes and class `logic`'s generated code. */
async function build(source: string, logic = 2) {
  const dir = await mkdtemp(join(tmpdir(), "tet-split-build-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: {
      strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true,
    }, include: ["game.ts"] }));
    await writeFile(join(dir, "game.ts"), `
      import { definePackage, DeviceClass, object, local, global, neighborhood, neighbor, event, observe, transaction, all,
        present, sequence, seconds } from ${JSON.stringify(authoring)};
      export const house = new DeviceClass("house", { state: object({ lights: global.number({ min: 0, max: 1 }, 1) }) },
        { singleton: true });
      export const player = new DeviceClass("player", { state: object({
        ecto: local.number({ min: 0, max: 100 }, 0), score: global.number({ min: 0, max: 1000 }, 0),
        late: global.number({ min: 0, max: 1000 }, 0), open: neighborhood.number({ min: 0, max: 1 }, 1),
      }) });
      ${source}
    `);
    const out = join(dir, "out");
    const result = await buildNativeGame(join(dir, "tsconfig.json"), out, { backend: "runtime", timeoutMs: 0 });
    const errors = result.diagnostics.filter(item => item.category === 1).map(item => formatDiagnostic(item)).join("");
    const bytes = result.files.length ? await readFile(join(out, "package.bin")) : undefined;
    const code = result.files.length ? await readFile(join(out, `class-${logic}.js`), "utf8") : "";
    return { errors, bytes, logic: code };
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
}

// magic, u16 name length, name, u32 revision, the pause byte, the root byte, then the execution ABI.
const header = (bytes: Buffer) => {
  const at = 1 + 2 + bytes.readUInt16LE(1) + 4;
  return { root: bytes[at + 1], abi: bytes[at + 2] };
};

const bust = `const seen = event.capture({ lights: observe.global(house.state.lights) });
  player.registerEvent("bust", seen, seen.lights.atLeast(1), sequence(player.state.ecto.add(1), player.state.score.add(1)),
    player.state.late.add(1));`;

test("the default mode builds ABI 2 classes with global fields, a global read and a merge action", async () => {
  const split = await build(`${bust}
    export default definePackage({ root: "full", classes: [house, player] });`);
  assert.equal(split.errors, "");
  assert.deepEqual(header(split.bytes!), { root: 1, abi: 2 });
  assert.match(split.logic, /api\.configure\(true, 2, 2\);/);
  // Fields by name: ecto 0, late 1, open 2, score 3. The house's lights recorded as kind 8; score global (scope 3) in
  // the state.
  assert.match(split.logic, /api\.observe\(1, 1, 0, 1, 8, 65537, 0, 0\);/);
  assert.match(split.logic, /api\.field\(\[3,0,1000,0,0,0,131076,0,0,3,2,4\]\);/);
  // The merge action is phase 2, which the root runs when it drops the global writes; the device never does.
  const flat = split.logic.replace(/\s+/g, "");
  assert.ok(flat.includes("if(phase===2){n.add(1,1);returntrue;}n.add(0,1);n.add(3,1);returntrue;"), split.logic);

  // Under "always" the classes stay Bayou's.
  const always = await build(`${bust.replace("player.state.late.add(1)", "player.state.ecto.subtract(1)")}
    export default definePackage({ root: "full", remoteReconciliation: "always", classes: [house, player] });`);
  assert.equal(always.errors, "");
  assert.deepEqual(header(always.bytes!), { root: 1, abi: 1 });
});

test("a merge action still writes global fields only", async () => {
  const local = await build(`${bust.replace("player.state.late.add(1)", "player.state.ecto.subtract(1)")}
    export default definePackage({ root: "full", classes: [house, player] });`);
  assert.match(local.errors, /GAME1016: The merge action of event "bust" writes local field "ecto"/);
});

test("transactions build in the default mode and stay refused under always", async () => {
  // A player gives a ghost nearby ectoplasm.
  const source = (options: string) => `
    export const ghost = new DeviceClass("ghost", { state: object({ soul: local.number({ min: 0, max: 5 }, 5) }) });
    const near = neighbor(ghost, { range: "near" });
    export const haunt = transaction("haunt", { initiator: player, responder: ghost, onPart: "loss", giveUpAfter: seconds(30) });
    haunt.move(player.state.ecto, ghost.state.soul, 1);
    player.registerEvent("give", near, all(present(near), player.state.ecto.atLeast(1)), haunt.start(near, {}));
    export default definePackage({ root: "full", classes: [house, player, ghost]${options} });`;
  // Classes are coded by name: ghost 1, house 2, player 3; the player initiates against class index 0, the ghost.
  const split = await build(source(""), 3);
  assert.equal(split.errors, "");
  assert.match(split.logic, /api\.transaction\(1, 1, 0, 30000, 0\);/);
  // An event without a merge action does nothing in phase 2: the root drops its global writes, and that is all.
  assert.ok(split.logic.replace(/\s+/g, "").includes("if(phase===2){returntrue;}"), split.logic);

  // Its rules write local fields only.
  const global = await build(source("").replace("export default", "haunt.onSettled(player.state.score.add(1));\n    export default"));
  assert.match(global.errors, /A transaction's rules write local fields only/);

  const always = await build(source(`, remoteReconciliation: "always"`));
  assert.match(always.errors, /GAME1016: Transaction "haunt" needs remoteReconciliation: "never"/);
});

test("every journal record fits one uplink event, 1,427 bytes (GAME1013)", () => {
  // An event's values at 4 bytes each after the E record's kind and code bytes, through a model: no event of today's
  // limits (64 capture elements) reaches the bound, which follows the uplink frame, not the event limits.
  const values = (n: number) => Array.from({ length: n }, (_, i) => ({ name: `v${i}`, code: i + 1, min: 0, max: 0xffff_ffff,
    count: 1, payloadWord: i + 1 }));
  const game = (n: number): NativeGame => ({ classInfo: { name: "player", code: 1, singleton: false }, fields: [], targets: [],
    predicates: [], operations: [{ name: "tell", predicate: 0, apply: [], reconcile: [], captures: values(n) }] });
  assert.deepEqual(frameProblems([game(356)], "full", true), []);
  assert.deepEqual(frameProblems([game(357)], "full", true).map(item => item.message), [
    "Event player.tell in its journal record may take 1430 bytes (2 fixed + 1428 for inputs, recorded reads and game time); " +
    "one uplink event holds 1427."]);
  // A pausable game's E record holds the session clock at its creation too.
  assert.deepEqual(frameProblems([game(356)], "full", true, true).map(item => item.message), [
    "Event player.tell in its journal record may take 1430 bytes (6 fixed + 1424 for inputs, recorded reads and game time); " +
    "one uplink event holds 1427."]);
  // Kept on the device alone, as under a partial root, it needs only fit a datagram.
  assert.deepEqual(frameProblems([game(357)], "partial"), []);
});
