import assert from "node:assert/strict";
import { mkdtemp, readdir, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { buildGame, type BuildResult } from "../analysis/game-build.js";
import { formatDiagnostic } from "../analysis/project.js";

function reports(result: BuildResult): string {
  return result.diagnostics.map(diagnostic => formatDiagnostic(diagnostic)).join("");
}

// The stress games: large authored packages near the device limits (tet/ts/games/stress-games/README.md).
for (const name of ["survival", "territory", "quest"]) {
  test(`builds the ${name} workload, warning of its mutable guard`, async () => {
    const generated = await mkdtemp(join(tmpdir(), `tet-stress-${name}-`));
    const project = fileURLToPath(new URL(`../../games/stress-games/${name}/tsconfig.json`, import.meta.url));
    try {
      const result = await buildGame(project, generated);
      const diagnosticText = reports(result);
      assert.ok(result.files.some(file => file.endsWith("package.bin")), diagnosticText);
      assert.match(diagnosticText, /warning GAME100[13]: /);
      assert.doesNotMatch(diagnosticText, /error /);
    } finally {
      await rm(generated, { recursive: true, force: true });
    }
  });
}

const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));
const projectConfig = {
  compilerOptions: { strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true },
  include: ["game.ts"],
};

async function buildScenario(source: string, check: (result: BuildResult) => void): Promise<void> {
  const temp = await mkdtemp(join(tmpdir(), "tet-workload-limit-"));
  try {
    const config = join(temp, "tsconfig.json");
    await Promise.all([
      writeFile(join(temp, "package.json"), '{"type":"module"}'),
      writeFile(config, JSON.stringify(projectConfig)),
      writeFile(join(temp, "game.ts"), `
        import { definePackage, DeviceClass, environment, event, global, local, object, random, sequence } from ${JSON.stringify(authoring)};
        ${source}
      `),
    ]);
    const result = await buildGame(config, temp);
    check(result);
    if (result.files.length === 0) {
      const remaining = await readdir(temp);
      assert.ok(!remaining.includes("package.bin"));
    }
  } finally {
    await rm(temp, { recursive: true, force: true });
  }
}

function fullClass(fields: number, events: number, targets = 32): string {
  const rows = Array.from({ length: fields }, (_, index) => `stock${index}: local.number(1)`);
  const counters = Array.from({ length: targets }, (_, index) => `delivery${index}: global.GCounter()`);
  const registrations = Array.from({ length: events }, (_, index) =>
    `owner.registerEvent("spend${index}", owner.state.stock0.atLeast(1), debit, debt);`);
  return `
    const owner = new DeviceClass("owner", { state: object({ ${[...rows, ...counters].join(", ")} }) });
    const debit = owner.state.stock0.subtract(1);
    const debt = owner.state.stock0.subtractClamped(1);
    ${registrations.join("\n")}
    export default definePackage({ root: "full", remoteReconciliation: "always", classes: [owner] });
  `;
}

test("accepts 32 scalar fields, events and predicates and 8 monotonic fields in the same class", async () => {
  await buildScenario(fullClass(32, 32, 8), result => {
    assert.equal(result.files.length, 2, reports(result));
    assert.equal(result.diagnostics.filter(diagnostic => diagnostic.code === 1001).length, 32);
  });
});

const captureScenario = (members: string, actions = "owner.state.stock.add(1)") => `
  const owner = new DeviceClass("owner", { state: object({ stock: local.number(1) }) });
  const captured = event.capture({ ${members} });
  const action = sequence(${actions});
  owner.registerEvent("spend", captured, owner.state.stock.atLeast(1), action, action);
  export default definePackage({ root: "full", remoteReconciliation: "always", classes: [owner] });
`;

test("accepts 24 recorded values, 32 capture names, 64 elements, and 64 updates together", async () => {
  const members = [
    "inputs: event.list(24, event.u32(0, 5))",
    "rolls: random.list(10, random.u32(1, 4))",
    ...Array.from({ length: 30 }, (_, index) => `draw${index}: random.u32(0, 1)`),
  ];
  const updates = Array(64).fill("owner.state.stock.add(captured.inputs.at(23))");
  await buildScenario(captureScenario(members.join(", "), updates.join(", ")), result => {
    assert.equal(result.files.length, 2, reports(result));
  });
});

const errors = [
  { title: "33 scalar fields", source: fullClass(33, 1), expected: /At most 32 scalar fields/ },
  { title: "9 monotonic fields", source: fullClass(1, 1, 9), expected: /has 9 monotonic fields; a device accepts at most 8/ },
  { title: "33 events", source: fullClass(1, 33), expected: /At most 32 events/ },
  {
    title: "a payload of 98 bytes",
    source: captureScenario("contents: event.list(24, event.u32(0, 4294967295))"),
    expected: /Event owner\.spend takes 98 B as a payload; a device accepts at most 96 B/,
  },
  {
    title: "33 capture names",
    source: captureScenario(Array.from({ length: 33 }, (_, index) => `draw${index}: random.u32(0, 1)`).join(", ")),
    expected: /up to 32 distinct keys/,
  },
  {
    title: "65 total capture elements",
    source: captureScenario("inputs: event.list(24, event.u32(0, 5)), rolls: random.list(41, random.u32(1, 4))"),
    expected: /At most 64 capture elements/,
  },
  {
    title: "65 updates",
    source: captureScenario("cost: event.u32(1, 12)", Array(65).fill("owner.state.stock.add(1)").join(", ")),
    expected: /supports at most 64 updates/,
  },
  {
    title: "cross-owner scalar predicates",
    source: `
      const root = new DeviceClass("root", { state: object({ storm: global.number(5) }) }, { singleton: true });
      const owner = new DeviceClass("owner", { state: object({ stock: local.number(1) }) });
      const action = owner.state.stock.add(1);
      owner.registerEvent("spend", root.state.storm.atLeast(5), action, action);
      export default definePackage({ root: "full", remoteReconciliation: "always", classes: [root, owner] });
    `,
    expected: /error GAME1011: A class reads another class.s fields only through observe or an LVar threshold/,
  },
  {
    title: "a conjunction of two stock predicates",
    source: `
      const owner = new DeviceClass("owner", {
        state: object({ ore: local.number(10), energy: local.number(10) }),
      });
      const action = owner.state.ore.subtract(1);
      owner.registerEvent("spend", owner.state.ore.atLeast(1) && owner.state.energy.atLeast(1), action, action);
      export default definePackage({ root: "full", remoteReconciliation: "always", classes: [owner] });
    `,
    expected: /support only static expressions/,
  },
  {
    title: "two stable contributions in one event",
    source: `
      const root = new DeviceClass("root", {
        state: object({ shipments: environment.GCounter(), railOpen: environment.Flag() }),
      }, { singleton: true });
      const owner = new DeviceClass("owner", { state: object({ stock: local.number(1) }) });
      owner.registerEvent("deliver", sequence(root.state.shipments.add(1), root.state.railOpen.raise()));
      export default definePackage({ root: "full", remoteReconciliation: "always", classes: [root, owner] });
    `,
    expected: /without a merge action needs remoteReconciliation: "never" or a game with a partial root/,
  },
];

for (const { title, source, expected } of errors) {
  test(`rejects ${title} before emitting a workload`, async () => {
    await buildScenario(source, result => {
      assert.equal(result.files.length, 0, reports(result));
      assert.match(reports(result), /error GAME10(03|05|11)/);
      assert.match(reports(result), expected);
    });
  });
}
