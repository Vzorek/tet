import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import ts from "typescript";
import { beforeLate } from "./package-tail.js";
import { buildGame } from "../analysis/game-build.js";
import { formatDiagnostic } from "../analysis/project.js";
import { partialGoldenSource } from "./partial-golden-source.js";

// docs/rules.md: the build decides which classes advertise and which keep a neighbor table, and
// each interaction's timing, and records them in the package.

const adapter = `(function(n) { n.adapter(function() { return []; }); n.renderer(function() {}); })(__mjaculusModules["tet-bayou"]);\n`;

/** The partial golden game with its `definePackage` call replaced by `definition`. */
function game(definition: string): string {
  return partialGoldenSource.replace("export default definePackage({ root: \"partial\", classes: [player] });", definition);
}

async function build(source: string) {
  const dir = await mkdtemp(join(tmpdir(), "tet-neighborhood-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "game.ts"), source);
    await writeFile(join(dir, "adapter.js"), adapter);
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: {
      strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true,
    }, include: ["game.ts"] }));
    const result = await buildGame(join(dir, "tsconfig.json"), join(dir, "out"), { package: {
      name: "nbhd", revision: 1, adapters: [{ className: "player", deviceType: "generic", path: join(dir, "adapter.js") }],
    } });
    // Messages only, never the diagnostics themselves: their source nodes make a failing assert's diff huge.
    // Not whether the classes fit a device, which only a build without the devices' engine says.
    const messages = (category: ts.DiagnosticCategory) => result.diagnostics.filter(item => item.category === category)
      .map(item => `${item.code} ${ts.flattenDiagnosticMessageText(item.messageText, "\n")}`)
      .filter(item => !item.startsWith("1005 Not checked:"));
    const bin = result.files.find(file => file.endsWith("package.bin"));
    // Its adapter is a stub that fires no event: what that leaves unused (GAME1030) is reachability.test.ts's.
    return { errors: messages(ts.DiagnosticCategory.Error),
      warnings: messages(ts.DiagnosticCategory.Warning).filter(item => !item.startsWith("1030 ")),
      report: result.diagnostics.map(item => formatDiagnostic(item)).join(""), bytes: bin ? await readFile(bin) : undefined,
      layouts: result.layouts ?? "" };
  } finally { await rm(dir, { recursive: true, force: true }); }
}

/** The class flags and neighborhood sections of class `name`, and the distance thresholds at the package's end. */
function neighborhoodOf(bytes: Buffer, name: string) {
  const at = bytes.indexOf(Buffer.concat([Buffer.from([name.length, 0]), Buffer.from(name)]));
  assert.ok(at > 0, `class ${name} in the package`);
  let offset = at + 2 + name.length;
  const flags = bytes[offset++]!;
  const advertise = flags & 8 ? { periodMs: bytes.readUInt32LE(offset), values: bytes[offset + 4] } : undefined;
  if (advertise) offset += 5 + 9 * advertise.values;
  const listens: { classIndex: number; leaveMs: number }[] = [];
  if (flags & 16) {
    const mask = bytes.readUInt32LE(offset);
    offset += 4;
    for (let index = 0; index < 32; ++index) {
      if (!((mask >>> index) & 1)) continue;
      listens.push({ classIndex: index, leaveMs: bytes.readUInt32LE(offset) });
      offset += 4;
    }
  }
  return { advertise, listens };
}

test("by default a class that reads its own neighborhood values advertises every 5 s and hears for 20 s", async () => {
  const { errors, warnings, bytes } = await build(partialGoldenSource);
  // The organizer may award "bonus" any number of times, so the timeline budget warns of it (GAME1015).
  // Its award's `open.atMost(1)` always holds, as open is at most 1 (GAME1033).
  assert.deepEqual([errors, warnings.filter(item => !item.startsWith("1015 ") && !item.startsWith("1033 "))], [[], []]);
  assert.deepEqual(warnings.filter(item => item.startsWith("1033 ")).map(item => item.split(" always")[0]),
    ['1033 The condition of "award"']);
  assert.deepEqual(warnings.filter(item => item.startsWith("1015 ")).map(item => item.split(" (")[0]),
    ['1015 Timeline event "bonus" may be pushed an unbounded number of times in one session']);
  // Classes in name order: player 0, the game 1. Only the player reads a neighborhood value, a player's carrying.
  assert.deepEqual(neighborhoodOf(bytes!, "player"),
    { advertise: { periodMs: 5000, values: 1 }, listens: [{ classIndex: 0, leaveMs: 20_000 }] });
  assert.deepEqual(neighborhoodOf(bytes!, "game"), { advertise: undefined, listens: [] });
  assert.deepEqual([...beforeLate(bytes!).subarray(-12)], [0, 0, 8, 0xc0, 0xd4, 0x01, 0x00, 0, 0, 0, 0, 0],
    "no device types, the runtime's defaults; no publications; a session is expected to last 8 hours; an auto merge after two minutes; no invariants; no schedule");
});

test("timing per pair, distance per device type, and warnings for doubtful timing", async () => {
  const { errors, warnings, bytes } = await build(game(`export const scout = deviceClass({ name: "scout" });
export default definePackage({ classes: [player, scout],
  neighborhood: { advertiseEvery: 10_000, pairs: [
    { listener: player, neighbor: player, advertiseEvery: 2000, leaveAfter: 5000 },
    { listener: scout, neighbor: player },
  ], distance: { generic: { touch: -45, near: -65 }, badge: { touch: -40, near: -60 } } } });`));
  assert.deepEqual(errors, []);
  const pairs = warnings.filter(item => !item.startsWith("1015 ") && !item.startsWith("1033 "));
  assert.equal(pairs.length, 2, pairs.join("\n"));
  assert.match(pairs[0]!, /^1014 The neighborhood pair scout hearing player has no effect/);
  assert.match(pairs[1]!, /^1014 player takes a player to have left after 5000 ms, under three of its 2000 ms/);
  assert.deepEqual(neighborhoodOf(bytes!, "player"),
    { advertise: { periodMs: 2000, values: 1 }, listens: [{ classIndex: 0, leaveMs: 5000 }] });
  // Device types sorted: badge, then generic; touch and near as signed bytes, then the default budgets.
  // After them: no publications, the expected hours, the auto merge delay, no invariants and no schedule.
  const head = beforeLate(bytes!);
  const tail = head.subarray(head.length - (1 + 1 + 5 + 6 + 1 + 7 + 6) - 11, -11);
  const budgets = [0x00, 0x20, 0x00, 0x08];
  assert.deepEqual([...tail],
    [2, 5, ...Buffer.from("badge"), 0xd8, 0xc4, ...budgets, 7, ...Buffer.from("generic"), 0xd3, 0xbf, ...budgets]);
});

test("table budgets per device type: the build prints what they hold and refuses one that holds nothing", async () => {
  const { errors, bytes, layouts } = await build(game(`export default definePackage({ classes: [player],
  deviceTypes: { generic: { neighborhoodBytes: 4096 } } });`));
  assert.deepEqual(errors, []);
  // A player's entry is 26 B and its one-byte beacon: 151 in 4 KiB, 303 in the default 8 KiB.
  const head = beforeLate(bytes!);
  assert.deepEqual([...head.subarray(head.length - (1 + 1 + 7 + 6) - 11, -11)],
    [1, 7, ...Buffer.from("generic"), 0xce, 0xba, 0x00, 0x10, 0x00, 0x08]);
  assert.match(layouts, /^device type generic \(4096 B neighbors, 2048 B transactions\): player 151 neighbors \(1 B beacons\)$/m);
  assert.match(layouts, /^other device types \(8192 B neighbors, 2048 B transactions\): player 303 neighbors \(1 B beacons\)$/m);
  const refused = async (deviceTypes: string) => (await build(game(
    `export default definePackage({ classes: [player], deviceTypes: ${deviceTypes} });`))).errors.join("\n");
  assert.match(await refused("{ generic: { neighborhoodBytes: 20 } }"), /player's neighbor table on device type generic holds no neighbor in 20 B/);
  assert.match(await refused("{ generic: { neighborhoodBytes: 70000 } }"), /neighborhoodBytes must be a literal integer from 1 through 65535/);
});

test("the neighborhood option is checked", async () => {
  const refused = async (neighborhood: string) =>
    (await build(game(`export default definePackage({ classes: [player], neighborhood: ${neighborhood} });`))).errors.join("\n");
  assert.match(await refused("{ advertiseEvery: 500 }"), /advertiseEvery must be at least 1000 ms/);
  assert.match(await refused("{ leaveAfter: 0 }"), /leaveAfter must be more than 0 ms/);
  assert.match(await refused("{ pairs: [{ listener: player, neighbor: player }, { listener: player, neighbor: player }] }"),
    /pair player hearing player is declared twice/);
  assert.match(await refused("{ pairs: [{ listener: player, neighbor: 3 }] }"), /not assignable to type .DeviceClass/);
  assert.match(await refused("{ distance: { generic: { touch: -70, near: -60 } } }"), /touch threshold \(-70 dBm\) must be above near/);
  assert.match(await refused("{ distance: { generic: { touch: -20, near: -200 } } }"), /near threshold must be a literal integer/);
});

test("a game declares how many hours a session lasts, which a full root checks its journal against", async () => {
  const { errors, bytes } = await build(game("export default definePackage({ classes: [player], expectedHours: 12 });"));
  assert.deepEqual(errors, []);
  assert.equal(beforeLate(bytes!).at(-10), 12, "the expected hours, before the auto merge delay, the invariants and the schedule");
  const refused = async (hours: string) => (await build(game(
    `export default definePackage({ classes: [player], expectedHours: ${hours} });`))).errors.join("\n");
  for (const hours of ["0", "256", "1.5"]) {
    assert.match(await refused(hours), /Package expectedHours must be a whole number of hours from 1 to 255/, hours);
  }
});
