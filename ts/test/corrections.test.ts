import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { buildGame } from "../analysis/game-build.js";
import { formatDiagnostic } from "../analysis/project.js";

// corrections and observe.global (docs/state.md,
// #global-reads): what the build accepts and refuses, and what it emits.
const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));

async function build(source: string) {
  const values = source.includes('"liveCorrections"') ? "" : "lights: Latest({ min: 0, max: 1 }, 1)";
  const dir = await mkdtemp(join(tmpdir(), "tet-reconciliation-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: {
      strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true,
    }, include: ["game.ts"] }));
    await writeFile(join(dir, "game.ts"), `
      import { definePackage, defineGame, deviceClass, event, observe, all, seconds, Latest, number } from ${JSON.stringify(authoring)};
      export const game = defineGame({ state: { global: { ${values} } } });
      export const player = deviceClass({ name: "player", state: {
        local: { ecto: number({ min: 0, max: 100 }, 0) },
        global: {
          score: number(0),
          late: number(0),
        },
      } });
      ${source}
    `);
    const out = join(dir, "out");
    const result = await buildGame(join(dir, "tsconfig.json"), out, { resourceLimit: 0 });
    const errors = result.diagnostics.filter(item => item.category === 1).map(item => formatDiagnostic(item)).join("");
    const bytes = result.files.length ? await readFile(join(out, "package.bin")) : undefined;
    const logic = result.files.length ? await readFile(join(out, "class-1.js"), "utf8") : "";
    return { errors, bytes, logic };
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
}

// magic, u16 name length, name, u32 revision, then the pause byte.
const pauseByte = (bytes: Buffer) => bytes[1 + 2 + bytes.readUInt16LE(1) + 4];

const bust = `player.on("bust", sequence(player.state.local.ecto.add(1), player.state.global.score.add(1)))
  .precondition(player.state.local.ecto.atMost(99), MERGE);`;

test("under never, the default, an event without a test of a shared value takes no merge action", async () => {
  const plain = await build(`player.on("plain", player.state.local.ecto.subtract(1))
    .precondition(player.state.local.ecto.atLeast(1));
    export default definePackage({ root: "full", classes: [player] });`);
  assert.equal(plain.errors, "");
  assert.equal(pauseByte(plain.bytes!), 0);

  const merged = await build(`import { sequence } from ${JSON.stringify(authoring)};
    ${bust.replace("MERGE", "player.state.global.late.add(1)")}
    export default definePackage({ root: "full", classes: [player] });`);
  assert.match(merged.errors, /GAME1003: The merge of event "bust" would never run: only tests of values of the game are checked again later/);
  assert.equal(merged.bytes, undefined);
});

test("always is the old rule: whole events, local merges, every guarded event needs a merge action", async () => {
  const always = await build(`import { sequence } from ${JSON.stringify(authoring)};
    ${bust.replace("MERGE", "player.state.local.ecto.subtract(1)")}
    export default definePackage({ root: "full", corrections: "liveCorrections", classes: [player] });`);
  assert.equal(always.errors, "");
  assert.equal(pauseByte(always.bytes!), 2 << 1);

  const unmerged = await build(`player.on("plain", player.state.local.ecto.subtract(1))
    .precondition(player.state.local.ecto.atLeast(1));
    export default definePackage({ root: "full", corrections: "liveCorrections", classes: [player] });`);
  assert.match(unmerged.errors, /GAME1003: Event "plain" without a merge action needs corrections: "pausedCorrectionsOnly"/);
});

test("ticks under always need no merge action: a refused firing does nothing", async () => {
  const ticks = await build(`player.every(seconds(1), player.state.local.ecto.subtract(1))
    .precondition(player.state.local.ecto.atLeast(1));
    export default definePackage({ root: "full", corrections: "liveCorrections", classes: [player] });`);
  assert.equal(ticks.errors, "");
  // The firing's apply branch, then an empty reconcile branch, whatever the generated layout.
  assert.ok(ticks.logic.replace(/\s+/g, "").includes("n.subtract(0,1);}else{}"));
});

test("encounters under always take no merge action: a refused one does nothing", async () => {
  const met = await build(`import { guards } from ${JSON.stringify(authoring)};
    player.onEnter(player, self => guards().when(self.state.local.ecto.atMost(99), self.state.local.ecto.add(1)));
    player.onLeave(player, self => self.state.local.ecto.add(1));
    export default definePackage({ root: "full", corrections: "liveCorrections", classes: [player] });`);
  assert.equal(met.errors, "");
  assert.ok(met.logic.replace(/\s+/g, "").includes("n.add(0,1);}else{}"));
});

test("a merge marked auto applies two minutes after its event, or as long as autoMergeAfter says", async () => {
  // The package ends with the u32 delay and an empty str32 of invariants.
  const delay = (bytes: Buffer) => bytes.readUInt32LE(bytes.length - 8);
  const plain = await build(`export default definePackage({ root: "full", classes: [player] });`);
  assert.equal(plain.errors, "");
  assert.equal(delay(plain.bytes!), 120_000);
  const quick = await build(`export default definePackage({ root: "full", autoMergeAfter: seconds(30), classes: [player] });`);
  assert.equal(quick.errors, "");
  assert.equal(delay(quick.bytes!), 30_000);
  const odd = await build(`export default definePackage({ root: "full", autoMergeAfter: 1500, classes: [player] });`);
  assert.match(odd.errors, /autoMergeAfter is whole seconds from seconds\(1\) to minutes\(1440\)/);
});

test("duringPause is refused; a partial root takes only pausedCorrectionsOnly", async () => {
  const paused = await build(`export default definePackage({ root: "full", allowPause: true, pausedEvents: "discard",
    corrections: "duringPause", classes: [player] });`);
  assert.match(paused.errors, /Type '"duringPause"' is not assignable to type 'Corrections/);
  assert.equal(paused.bytes, undefined);

  const partial = await build(`export default definePackage({ root: "partial", corrections: "liveCorrections",
    classes: [player] });`);
  assert.match(partial.errors, /GAME1011: A game with a partial root cannot have corrections: "liveCorrections"/);
});

test("observe.global records a value of the game, and nothing else", async () => {
  const read = await build(`const seen = player.input("bust", { lights: observe.global(game.state.global.lights) });
    player.on(seen, [player.state.local.ecto.add(1), player.state.global.score.add(1)]).precondition(seen.lights.atLeast(1));
    export default definePackage({ root: "full", classes: [player] });`);
  assert.equal(read.errors, "");
  assert.match(read.logic, /api\.observe\(1, 1, 0, 1, 8, 0, 0, 0\);/);

  const own = await build(`const seen = player.input("look", { score: observe.global(player.state.global.score as any) });
    player.on(seen, player.state.local.ecto.add(1)).precondition(seen.score.atLeast(1));
    export default definePackage({ root: "full", classes: [player] });`);
  assert.match(own.errors, /observe\.global reads a value of the game/);
});
