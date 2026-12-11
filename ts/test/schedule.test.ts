import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { test } from "node:test";
import { runInNewContext } from "node:vm";
import ts from "typescript";
import { buildGame } from "../analysis/game-build.js";
import { deviceLimitProblems } from "../analysis/device-limits.js";
import { verifyScopedGame } from "../analysis/scoped-verification.js";
import type { GameModel, Operation } from "../analysis/game-model.js";

const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));
const message = (d: ts.Diagnostic) => ts.flattenDiagnosticMessageText(d.messageText, "\n");
const errors = (diagnostics: readonly ts.Diagnostic[]) => diagnostics
  .filter(d => d.category === ts.DiagnosticCategory.Error).map(message);

async function scratch<T>(source: string, body: (project: string, dir: string) => Promise<T>): Promise<T> {
  const dir = await mkdtemp(join(tmpdir(), "tet-schedule-"));
  try {
    await writeFile(join(dir, "game.mts"), source.replaceAll("AUTHORING", JSON.stringify(authoring)));
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: { strict: true, module: "NodeNext", target: "ES2022" }, files: ["game.mts"] }));
    return await body(join(dir, "tsconfig.json"), dir);
  } finally { await rm(dir, { recursive: true, force: true }); }
}

const header = `import { deviceClass, setup, event, all, sequence, guards, seconds, definePackage, GCounter, number } from AUTHORING;
const player = deviceClass({ name: "player", state: { local: { rings: number({ min: 0, max: 9 }, 0) } } });
const ring = player.state.local.rings.add(1);
`;
const footer = `export default definePackage({ root: "full", remoteReconciliation: "always", classes: [player] });\n`;

async function buildErrors(body: string, options: Parameters<typeof buildGame>[2] = {}): Promise<string> {
  return scratch(`${header}${body}${footer}`, async (project, dir) =>
    errors((await buildGame(project, join(dir, "out"), { ...options })).diagnostics).join("\n"));
}

/** A class with a due-time field (code 2) and a scheduled `ring` that the `arm` event schedules. */
function scheduled(predicates: GameModel["predicates"], operations: Operation[]): GameModel {
  return { classInfo: { name: "player", code: 1, singleton: false },
    fields: [{ name: "rings", section: "state", value: 0, min: 0, max: 9 },
      { name: "ring__due", section: "state", value: 0, min: 0, max: 0xffff_ffff }],
    targets: [], predicates, operations };
}

test("the schedule example builds; scheduled events read a mutable due time and are never proven stable", async () => {
  const output = await mkdtemp(join(tmpdir(), "tet-schedule-example-"));
  try {
    const project = fileURLToPath(new URL("../../games/schedule/tsconfig.json", import.meta.url));
    const result = await buildGame(project, output, { resourceLimit: 10_000_000 });
    assert.deepEqual(errors(result.diagnostics), []);
    for (const name of ["ring", "tick"]) {
      const verification = result.verification?.find(item => item.operation === name);
      // A concurrent instance, a cancel or a reschedule changes the pending time, so the guard can flip.
      assert.equal(verification?.preconditionStability.status, "disproven");
      assert.equal(verification?.predicateMonotonicity.status, "disproven");
      assert.equal(verification?.predicateElided, false);
    }
    // No merge-never-runs warning: the injected consumption is not part of the author's action.
    assert.equal(result.diagnostics.some(d => d.code === 1006), false);

    const logic = await readFile(join(output, "class-1.js"), "utf8");
    // Due fields follow the declared ones; scheduled events record their time and name their field.
    assert.match(logic, /api\.field\(\[4,0,4294967295,0,0,0,65541,0,0,1,4,\d+\]\);\n\s*api\.field\(\[5,0,4294967295,0,0,0,65542,0,0,1,4,\d+\]\);/);
    assert.match(logic, /api\.recordTime\(2\);\n\s*api\.schedule\(2, 4\);/);
    assert.match(logic, /api\.recordTime\(5\);\n\s*api\.schedule\(5, 5\);/);
    assert.match(logic, /return n\.read\(4\) >= 1 && n\.eventTime\(\) >= n\.read\(4\) && n\.read\(2\) >= 0;/);
    assert.match(logic, /n\.set\(4, n\.eventTime\(\)\); n\.add\(4, 30000\);/);

    // Run the generated handlers against a tiny native stand-in.
    const state = [0, 0, 0, 0, 0, 0];
    let time = 0;
    let valid = true;
    let handler: (event: number, phase: number) => boolean = () => false;
    const registered: number[][] = [];
    runInNewContext(logic, { __mjaculusModules: { "tet-bayou": {
      configure() {}, field() {}, event() {}, captureDefinition() {}, recordTime() {},
      schedule(event: number, field: number) { registered.push([event, field]); },
      install(callback: typeof handler) { handler = callback; },
      read: (code: number) => state[code],
      set: (code: number, value: number) => { if (valid) state[code] = value; },
      add: (code: number, value: number) => {
        if (state[code] + value > 0xffff_ffff) valid = false; else state[code] += value;
      },
      subtract: (code: number, value: number) => { state[code] -= value; },
      eventTime: () => time,
    } } });
    assert.deepEqual(registered, [[2, 4], [5, 5]]);
    const run = (event: number, at: number) => {
      time = at;
      valid = true;
      if (!handler(event, 0)) return false;
      handler(event, 1);
      return valid;
    };
    assert.equal(run(1, 1000), true);
    assert.equal(state[4], 31_000);
    assert.equal(run(2, 30_999), false);
    assert.equal(run(2, 31_000), true);
    assert.deepEqual([state[2], state[4]], [1, 0]);
    // A schedule past the u32 clock fails the action as a whole.
    assert.equal(run(1, 0xffff_ffff - 10), false);
  } finally {
    await rm(output, { recursive: true, force: true });
  }
});

test("the scalar model: a due guard is unstable, a schedule overflows past u32, and untimed schedules are unknown", async () => {
  const ringOperation: Operation = { name: "ring", predicate: 1, timed: true, due: 2,
    apply: [{ code: 2, kind: "set", value: 0 }, { code: 1, kind: "add", value: 1 }], reconcile: [{ code: 1, kind: "add", value: 1 }] };
  const arm: Operation = { name: "arm", predicate: 0, timed: true,
    apply: [{ code: 2, kind: "schedule", value: 30_000 }], reconcile: [{ code: 2, kind: "schedule", value: 30_000 }] };
  const game = scheduled([{ name: "ringDue", source: "due", code: 2, value: 0 }], [ringOperation, arm]);
  const [ring, armed] = await verifyScopedGame(game);
  assert.equal(ring.preconditionStability.status, "disproven");
  assert.equal(ring.predicateAlwaysTrue.status, "disproven");
  // Scheduling is enabled at any recorded time, but its effect fails past u32; that is part of the precondition.
  assert.equal(armed.preconditionStability.status, "proven");
  assert.equal(armed.invariantPreservation.status, "proven");

  // Without a recorded time neither a due guard nor a schedule is modeled: unknown, never proven.
  const untimed = scheduled([{ name: "ringDue", source: "due", code: 2, value: 0 }],
    [{ ...ringOperation, timed: false }, { ...arm, timed: false }]);
  for (const result of await verifyScopedGame(untimed)) {
    assert.equal(result.preconditionStability.status, "unknown");
    assert.equal(result.commutativity.status, "unknown");
  }
});

test("timers are checked at build time", async () => {
  assert.equal(await buildErrors(`const alarm = player.timer("ring");
player.on("arm", alarm.start(seconds(5))).precondition(player.state.local.rings.atLeast(0), ring);
player.on(alarm, ring).precondition(player.state.local.rings.atLeast(0), ring);
`), "");
  assert.match(await buildErrors(`player.on(player.timer("ring"), ring);\n`),
    /Nothing starts the timer "ring": no event or reaction has ring\.start\(ms\)/);
  // One whose rule branches, and one that is only cancelled.
  assert.match(await buildErrors(`player.on(player.timer("ring"), guards().when(player.state.local.rings.atLeast(1), ring).else(ring));\n`),
    /Nothing starts the timer "ring"/);
  assert.match(await buildErrors(`const alarm = player.timer("ring");
player.on("off", alarm.cancel());
player.on(alarm, ring);\n`), /Nothing starts the timer "ring"/);
  assert.match(await buildErrors(`player.on("arm", [ring, player.timer("ring").start(seconds(5))]);\n`),
    /Nothing uses the timer "ring": say what it does/);
  await scratch(`${header}const other = deviceClass({ name: "other", state: { local: { n: number({ min: 0, max: 9 }, 0) } } });
const alarm = other.timer("ring");
other.on(alarm, other.state.local.n.set(1));
other.on("own", alarm.start(seconds(5)));
player.on("arm", [ring, alarm.start(seconds(5))]);
${footer.replace("[player]", "[other, player]")}`, async (project, dir) => assert.match(
    errors((await buildGame(project, join(dir, "out"))).diagnostics).join("\n"), /A rule starts and cancels its own class's timers/));
  assert.match(await buildErrors(`const alarm = player.timer("ring");
player.on("arm", alarm.start(999));
player.on(alarm, ring);
`), /A timer's delay must be at least 1000 ms/);
  const imports = header.split("\n")[0] + "\n";
  // A delay may be a param whose declared minimum is at least a second, and no other field.
  const timed = (min: number, delay: string) => `const timer = deviceClass({
  name: "timer",
  params: { wait: setup.number({ min: ${min}, max: 60000 }) },
  state: { local: { rings: number({ min: 0, max: 9 }, 0) } },
});
const ring = timer.timer("ring");
timer.on("arm", ring.start(${delay})).precondition(timer.state.local.rings.atLeast(0));
timer.on(ring, timer.state.local.rings.add(1));
export default definePackage({ root: "full", classes: [timer] });
`;
  await scratch(`${imports}${timed(1000, "timer.params.wait")}`, async (project, dir) => {
    const runtime = await buildGame(project, join(dir, "runtime"));
    assert.deepEqual(errors(runtime.diagnostics), []);
    const logic = await readFile(join(dir, "runtime", "class-1.js"), "utf8");
    assert.match(logic, /n\.set\(2, n\.eventTime\(\)\); n\.add\(2, n\.read\(0\)\);/);
  });
  for (const [min, delay, error] of [[999, "timer.params.wait", /at least 1000 ms: declare the param's min so/],
    [1000, "timer.state.local.rings", /A timer's delay is a literal or a param of this class/]] as const) {
    await scratch(`${imports}${timed(min, delay)}`, async (project, dir) => {
      assert.match(errors((await buildGame(project, join(dir, "out"))).diagnostics).join("\n"), error);
    });
  }
  // A self-scheduling event and a cancel build.
  await scratch(`${header}const tick = player.timer("tick");
player.on(tick, sequence(ring, tick.start(seconds(1)))).precondition(player.state.local.rings.atLeast(0), ring);
player.on("stop", tick.cancel()).precondition(player.state.local.rings.atLeast(0), ring);
${footer}`, async (project, dir) => {
    const runtime = await buildGame(project, join(dir, "runtime"));
    assert.deepEqual(errors(runtime.diagnostics), []);
    const logic = await readFile(join(dir, "runtime", "class-1.js"), "utf8");
    assert.match(logic, /n\.set\(1, 0\);\n\s*n\.add\(0, 1\);\n\s*n\.set\(1, n\.eventTime\(\)\); n\.add\(1, 1000\);/);
  });
});

test("a pausable package records each event's creation time, refuses stable events and says so in its package byte", async () => {
  const game = scheduled([], [{ name: "full", predicate: 0, timed: true, apply: [], reconcile: [],
    captures: [{ name: "inputs", code: 1, min: 0, max: 9, count: 87, payloadWord: 1 }] }]);
  // The code and mark bytes, 87 u8 inputs and the u32 game time; pausable, the u32 creation time too.
  assert.deepEqual(deviceLimitProblems(game), []);
  assert.match(deviceLimitProblems(game, true)[0].message, /full takes 97 B as a payload; a device accepts at most 96 B/);

  // The counter is global, so the game has a full root.
  const counted = `import { deviceClass, definePackage, GCounter, number } from AUTHORING;
const player = deviceClass({ name: "player", state: { local: { seen: GCounter() }, global: { n: number({ min: 0, max: 9 }, 0) } } });
player.on("add", player.state.global.n.add(1)).precondition(player.state.global.n.atLeast(0));
`;
  const stable = `${counted}player.on("see", player.state.local.seen.add(1));
`;
  // magic, u16 name length, name, u32 revision, then the pause byte.
  const pauseByte = (bytes: Buffer) => bytes[1 + 2 + bytes.readUInt16LE(1) + 4];

  // Not pausable by default: no pause byte, and stable events are allowed.
  await scratch(`${stable}export default definePackage({ classes: [player] });\n`, async (project, dir) => {
    const result = await buildGame(project, join(dir, "out"));
    assert.deepEqual(errors(result.diagnostics), []);
    assert.equal(pauseByte(await readFile(join(dir, "out", "package.bin"))), 0);
  });
  await scratch(`${stable}export default definePackage({ allowPause: false, classes: [player] });\n`, async (project, dir) => {
    const result = await buildGame(project, join(dir, "out"));
    assert.deepEqual(errors(result.diagnostics), []);
  });

  await scratch(`${counted}export default definePackage({ allowPause: true, pausedEvents: "discard", classes: [player] });\n`,
    async (project, dir) => {
      const result = await buildGame(project, join(dir, "out"));
      assert.deepEqual(errors(result.diagnostics), []);
      assert.equal(pauseByte(await readFile(join(dir, "out", "package.bin"))), 1);
      // A pausable game may run merges under a partial root, so the merge-never-runs warning does not apply.
      assert.equal(result.diagnostics.some(d => d.code === 1006), false);
      const conflict = await buildGame(project, join(dir, "conflict"), {
        package: { name: "x", revision: 1, allowPause: false } });
      assert.match(errors(conflict.diagnostics).join("\n"), /declares allowPause true but the build asks for false/);
    });

  // Pausable through the build options, as the CLI's --allow-pause --paused-events discard.
  await scratch(`${counted}export default definePackage({ classes: [player] });\n`, async (project, dir) => {
    const result = await buildGame(project, join(dir, "out"), {
      package: { name: "x", revision: 1, allowPause: true, pausedEvents: "discard" } });
    assert.deepEqual(errors(result.diagnostics), []);
    assert.equal(pauseByte(await readFile(join(dir, "out", "package.bin"))), 1);
    const missing = await buildGame(project, join(dir, "missing"), {
      package: { name: "x", revision: 1, allowPause: true } });
    assert.match(errors(missing.diagnostics).join("\n"), /A pausable game must declare pausedEvents: "discard"/);
  });

  // allowPause without the discard policy, and a policy without allowPause, are build errors.
  await scratch(`${counted}export default definePackage({ allowPause: true, classes: [player] });\n`, async (project, dir) => {
    const result = await buildGame(project, join(dir, "out"));
    assert.match(errors(result.diagnostics).join("\n"), /A pausable game must declare pausedEvents: "discard"/);
    assert.deepEqual(result.files, []);
  });
  await scratch(`${counted}export default definePackage({ pausedEvents: "discard", classes: [player] });\n`, async (project, dir) => {
    const result = await buildGame(project, join(dir, "out"));
    assert.match(errors(result.diagnostics).join("\n"), /pausedEvents applies only to a pausable game/);
  });

  // Stable events are refused only when the game is pausable.
  await scratch(`${stable}export default definePackage({ allowPause: true, pausedEvents: "discard", classes: [player] });\n`,
    async (project, dir) => {
      const result = await buildGame(project, join(dir, "out"));
      assert.match(errors(result.diagnostics).join("\n"), /see: a pausable game cannot have stable events/);
    });

  // The keep policy is gone.
  await scratch(`${counted}export default definePackage({ allowPause: true, pausedEvents: "keep", classes: [player] });\n`,
    async (project, dir) => {
      const result = await buildGame(project, join(dir, "out"));
      assert.match([...errors(result.diagnostics)].join("\n"), /pausedEvents must be discard|not assignable/);
    });
});
