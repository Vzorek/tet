import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { test } from "node:test";
import ts from "typescript";
import { beforeLate } from "./package-tail.js";
import { buildGame } from "../analysis/game-build.js";

// The game's schedule, definePackage({ schedule }) (docs/rules.md#schedule).

const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));
const errors = (diagnostics: readonly ts.Diagnostic[]) => diagnostics
  .filter(d => d.category === ts.DiagnosticCategory.Error)
  .map(d => ts.flattenDiagnosticMessageText(d.messageText, "\n"));

async function build(schedule: string, once = false) {
  const dir = await mkdtemp(join(tmpdir(), "tet-game-schedule-"));
  try {
    await writeFile(join(dir, "game.mts"), `import { defineGame, definePackage, deviceClass, event, minutes, gameTime, after, sinceStart, setup, runtime, number } from ${JSON.stringify(authoring)};
export const game = defineGame({ params: { round: setup.number({ min: 60, max: 3600 }), hit: runtime.number({ min: 0, max: 9 }, 1) } });
export const alarm = game.timelineEvent("alarm", { team: event.u32(0, 3) }${once ? ", { once: true }" : ""});
export const player = deviceClass({ name: "player", state: { local: { alarms: number({ min: 0, max: 9 }, 0) } } });
player.on(alarm, player.state.local.alarms.add(1));
export default definePackage({ root: "partial", classes: [player], schedule: [${schedule}] });
`);
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: { strict: true, module: "NodeNext", target: "ES2022" }, files: ["game.mts"] }));
    const result = await buildGame(join(dir, "tsconfig.json"), join(dir, "out"));
    const read = async (name: string) => result.files.some(file => file.endsWith(name)) ? readFile(join(dir, "out", name)) : undefined;
    const logic = await Promise.all(result.files.filter(file => file.endsWith(".js")).map(file => readFile(file, "utf8")));
    return { errors: errors(result.diagnostics), package: await read("package.bin"), logic: logic.join("\n") };
  } finally { await rm(dir, { recursive: true, force: true }); }
}

/** The package's schedule, its last bytes: per step action, clock, flags and time. */
function steps(package_: Buffer, count: number) {
  const bytes = beforeLate(package_);
  const at = bytes.length - count * 7;
  assert.equal(bytes[at - 1], count, "the step count before the steps");
  return Array.from({ length: count }, (_, i) => {
    const step = bytes.subarray(at + i * 7);
    return { action: step[0], clock: step[1], flags: step[2], time: step.readUInt32LE(3) };
  });
}

test("a schedule's steps go into the package, and a sent timeline event is the root's event", async () => {
  const built = await build(`
    { do: "pause", at: gameTime(game.params.round), prepared: true },
    { do: "start", at: after(300) },
    { send: alarm.send({ team: 2 }), at: after(60) },
    { do: "pause", at: sinceStart(3600), prepared: true },
    { do: "provision", at: after(1) },`);
  assert.deepEqual(built.errors, []);
  const [round, start, send, hour, provision] = steps(built.package!, 5);
  assert.deepEqual([round.action, round.clock, round.flags], [1, 0, 1 | 2], "a prepared pause by game time, on a setup value");
  assert.notEqual(round.time, 0, "the setup key");
  assert.deepEqual(start, { action: 0, clock: 1, flags: 0, time: 300 }, "in seconds");
  assert.deepEqual(send, { action: 4, clock: 1, flags: 0, time: 60 });
  assert.deepEqual(hour, { action: 1, clock: 2, flags: 1, time: 3600 });
  assert.deepEqual(provision, { action: 2, clock: 1, flags: 0, time: 1 });
  assert.match(built.logic, /api\.step\(\d+, 2\);/, "the root's event that sends step 2's timeline event");
});

test("a schedule refuses what it cannot do", async () => {
  assert.match((await build(`{ send: alarm.send({ team: 0 }), at: after(1000), prepared: true }`)).errors.join("\n"),
    /Only a lasting timeline event is sent prepared/);
  assert.match((await build(`{ do: "pause", at: gameTime(game.params.hit) }`)).errors.join("\n"),
    /a literal or a setup param of the game, not a runtime one/);
  assert.match((await build(`{ send: alarm.send({ team: 0 }), at: after(1000) }`, true)).errors.join("\n"),
    /declared once, so the schedule does not send it/);
  assert.match((await build(`{ do: "pause", at: 1000 }`)).errors.join("\n"), /not assignable to type .ScheduleTime./);
  assert.match((await build(`{ do: "pause", at: gameTime(minutes(15)) }`)).errors.join("\n"),
    /whole seconds: write 900, not seconds\(900\) or minutes\(15\)/);
  assert.match((await build(`{ do: "pause", at: gameTime(1.5) }`)).errors.join("\n"), /schedule time in seconds must be a literal integer/);
});
