import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { buildNativeGame } from "../analysis/native-game.js";
import { formatDiagnostic } from "../analysis/project.js";

// remoteReconciliation and observe.global (tet/docs/neighborhood-interactions.md#remote-reconciliation,
// #global-reads): what the build accepts and refuses, and what it emits.
const authoring = fileURLToPath(new URL("../../native/authoring.js", import.meta.url));

async function build(source: string) {
  const dir = await mkdtemp(join(tmpdir(), "tet-reconciliation-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: {
      strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true,
    }, include: ["game.ts"] }));
    await writeFile(join(dir, "game.ts"), `
      import { definePackage, DeviceClass, object, local, global, event, observe, all, seconds } from ${JSON.stringify(authoring)};
      export const house = new DeviceClass("house", { state: object({ lights: global.number({ min: 0, max: 1 }, 1) }) },
        { singleton: true });
      export const player = new DeviceClass("player", { state: object({
        ecto: local.number({ min: 0, max: 100 }, 0), score: global.number(0), late: global.number(0),
      }) });
      ${source}
    `);
    const out = join(dir, "out");
    const result = await buildNativeGame(join(dir, "tsconfig.json"), out, { backend: "runtime", timeoutMs: 0 });
    const errors = result.diagnostics.filter(item => item.category === 1).map(item => formatDiagnostic(item)).join("");
    const bytes = result.files.length ? await readFile(join(out, "package.bin")) : undefined;
    const logic = result.files.length ? await readFile(join(out, "class-2.js"), "utf8") : "";
    return { errors, bytes, logic };
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
}

// magic, u16 name length, name, u32 revision, then the pause byte.
const pauseByte = (bytes: Buffer) => bytes[1 + 2 + bytes.readUInt16LE(1) + 4];

const bust = `player.registerEvent("bust", player.state.ecto.atMost(99),
  sequence(player.state.ecto.add(1), player.state.score.add(1)), MERGE);`;

test("under never, the default, a merge action writes global fields only, and an event may have none", async () => {
  const global = await build(`import { sequence } from ${JSON.stringify(authoring)};
    ${bust.replace("MERGE", "player.state.late.add(1)")}
    player.registerEvent("plain", player.state.ecto.atLeast(1), player.state.ecto.subtract(1));
    export default definePackage({ root: "full", classes: [house, player] });`);
  assert.equal(global.errors, "");
  assert.equal(pauseByte(global.bytes!), 0);

  const local = await build(`import { sequence } from ${JSON.stringify(authoring)};
    ${bust.replace("MERGE", "player.state.ecto.subtract(1)")}
    export default definePackage({ root: "full", classes: [house, player] });`);
  assert.match(local.errors, /GAME1016: The merge action of event "bust" writes local field "ecto": under remoteReconciliation: "never" local effects are final/);
  assert.equal(local.bytes, undefined);
});

test("always is the old rule: whole events, local merges, every guarded event needs a merge action", async () => {
  const always = await build(`import { sequence } from ${JSON.stringify(authoring)};
    ${bust.replace("MERGE", "player.state.ecto.subtract(1)")}
    export default definePackage({ root: "full", remoteReconciliation: "always", classes: [house, player] });`);
  assert.equal(always.errors, "");
  assert.equal(pauseByte(always.bytes!), 2 << 1);

  const unmerged = await build(`player.registerEvent("plain", player.state.ecto.atLeast(1), player.state.ecto.subtract(1));
    export default definePackage({ root: "full", remoteReconciliation: "always", classes: [house, player] });`);
  assert.match(unmerged.errors, /GAME1003: Event "plain" without a merge action needs remoteReconciliation: "never"/);
});

test("ticks under always need no merge action: a refused firing does nothing", async () => {
  const ticks = await build(`player.tick("drain", seconds(1), player.state.ecto.atLeast(1), player.state.ecto.subtract(1));
    export default definePackage({ root: "full", remoteReconciliation: "always", classes: [house, player] });`);
  assert.equal(ticks.errors, "");
  // The firing's apply branch, then an empty reconcile branch, whatever the generated layout.
  assert.ok(ticks.logic.replace(/\s+/g, "").includes("n.subtract(0,1);}else{}"));
});

test("encounters under always take no merge action: a refused one does nothing", async () => {
  const met = await build(`import { neighbor } from ${JSON.stringify(authoring)};
    const other = neighbor(player);
    player.onEnter("meet", other, player.state.ecto.atMost(99), player.state.ecto.add(1));
    player.onLeave("part", other, player.state.ecto.add(1));
    export default definePackage({ root: "full", remoteReconciliation: "always", classes: [house, player] });`);
  assert.equal(met.errors, "");
  assert.ok(met.logic.replace(/\s+/g, "").includes("n.add(0,1);}else{}"));
});

test("duringPause is refused; a partial root takes only never", async () => {
  const paused = await build(`export default definePackage({ root: "full", allowPause: true, pausedEvents: "discard",
    remoteReconciliation: "duringPause", classes: [house, player] });`);
  assert.match(paused.errors, /Type '"duringPause"' is not assignable to type 'RemoteReconciliation/);
  assert.equal(paused.bytes, undefined);

  const partial = await build(`export default definePackage({ root: "partial", remoteReconciliation: "always",
    classes: [house, player] });`);
  assert.match(partial.errors, /GAME1011: A game with a partial root cannot have remoteReconciliation: "always"/);
});

test("observe.global records a singleton's value and the owner's game time at publishing", async () => {
  const read = await build(`import { sequence } from ${JSON.stringify(authoring)};
    const seen = event.capture({ lights: observe.global(house.state.lights) });
    player.registerEvent("bust", seen, all(seen.lights.atLeast(1), seen.lights.heardWithin(seconds(60))),
      sequence(player.state.ecto.add(1), player.state.score.add(1)), player.state.late.add(1));
    export default definePackage({ root: "full", classes: [house, player] });`);
  assert.equal(read.errors, "");
  // The lights (kind 8, field code 65537), then the time they were published (kind 6, of capture 1), then the event's time.
  assert.match(read.logic, /api\.observe\(1, 1, 0, 1, 8, 65537, 0, 0\);\n  api\.observe\(1, 2, 0, 4294967295, 6, 0, 0, 1\);\n  api\.recordTime\(1\);/);
  assert.match(read.logic, /return n\.capture\(1, 0\) >= 1 && n\.eventTime\(\) <= n\.capture\(2, 0\) \+ 60000;/);

  const own = await build(`const seen = event.capture({ score: observe.global(player.state.score) });
    player.registerEvent("look", seen, seen.score.atLeast(1), player.state.ecto.add(1));
    export default definePackage({ root: "full", classes: [house, player] });`);
  assert.match(own.errors, /observe\.global reads a global field of the singleton class/);

  const partial = await build(`const seen = event.capture({ lights: observe.global(house.state.lights) });
    player.registerEvent("look", seen, seen.lights.atLeast(1), player.state.ecto.add(1));
    export default definePackage({ root: "partial", classes: [house, player] });`);
  assert.match(partial.errors, /GAME1011/);
});
