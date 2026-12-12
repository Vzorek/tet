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

// The stress games: large authored packages near the device limits (ts/games/stress-games/README.md).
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
        import { definePackage, defineGame, deviceClass, event, random, sequence, Flag, Sum, number } from ${JSON.stringify(authoring)};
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
  const rows = Array.from({ length: fields }, (_, index) => `stock${index}: number(1)`);
  const counters = Array.from({ length: targets }, (_, index) => `delivery${index}: Sum()`);
  const registrations = Array.from({ length: events }, (_, index) =>
    `owner.on("spend${index}", debit).precondition(owner.state.local.stock0.atLeast(1), debt);`);
  // Values of the game that only grow are each class's monotonic fields; a device's own Sum is a scalar field.
  return `
    const game = defineGame({ state: { global: { ${counters.join(", ")} } } });
    const owner = deviceClass({ name: "owner", state: { local: { ${rows.join(", ")} } } });
    const debit = owner.state.local.stock0.subtract(1);
    const debt = owner.state.local.stock0.subtractClamped(1);
    ${registrations.join("\n")}
    export default definePackage({ root: "full", corrections: "liveCorrections", classes: [owner] });
  `;
}

test("accepts 32 scalar fields, events and predicates and 8 monotonic fields in the same class", async () => {
  await buildScenario(fullClass(32, 32, 8), result => {
    assert.equal(result.files.length, 3, reports(result));
    assert.equal(result.diagnostics.filter(diagnostic => diagnostic.code === 1001).length, 32);
  });
});

const captureScenario = (members: string, actions = "owner.state.local.stock.add(1)") => `
  const owner = deviceClass({ name: "owner", state: { local: { stock: number(1) } } });
  const captured = owner.input("spend", { ${members} });
  const action = sequence(${actions});
  owner.on(captured, action).precondition(owner.state.local.stock.atLeast(1), action);
  export default definePackage({ root: "full", corrections: "liveCorrections", classes: [owner] });
`;

test("accepts 24 recorded values, 32 capture names, 64 elements, and 64 updates together", async () => {
  const members = [
    "inputs: event.list(24, event.u32(0, 5))",
    "rolls: random.list(10, random.u32(1, 4))",
    ...Array.from({ length: 30 }, (_, index) => `draw${index}: random.u32(0, 1)`),
  ];
  const updates = Array(64).fill("owner.state.local.stock.add(captured.inputs.at(23))");
  await buildScenario(captureScenario(members.join(", "), updates.join(", ")), result => {
    assert.equal(result.files.length, 3, reports(result));
  });
});

const errors = [
  { title: "33 scalar fields", source: fullClass(33, 1), expected: /At most 32 fields are supported per class/ },
  { title: "9 monotonic fields", source: fullClass(1, 1, 9), expected: /has 9 monotonic fields; a device accepts at most 8/ },
  { title: "33 events", source: fullClass(1, 33), expected: /At most 32 events/ },
  {
    title: "a payload of 98 bytes",
    source: captureScenario("contents: event.list(24, event.u32(0, 4294967295))"),
    expected: /Event owner\.spend takes 102 B as a payload; a device accepts at most 96 B/,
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
    source: captureScenario("cost: event.u32(1, 12)", Array(65).fill("owner.state.local.stock.add(1)").join(", ")),
    expected: /supports at most 64 updates/,
  },
  {
    title: "cross-owner scalar predicates",
    source: `
      const game = defineGame({ state: { local: { storm: number(5) } } });
      const owner = deviceClass({ name: "owner", state: { local: { stock: number(1) } } });
      const action = owner.state.local.stock.add(1);
      owner.on("spend", action).precondition(game.state.local.storm.atLeast(5), action);
      export default definePackage({ root: "full", corrections: "liveCorrections", classes: [owner] });
    `,
    expected: /error GAME1011: A class reads another class.s fields only through its neighbors/,
  },
  {
    title: "a conjunction of two stock predicates",
    source: `
      const owner = deviceClass({
        name: "owner",
        state: { local: { ore: number(10), energy: number(10) } },
      });
      const action = owner.state.local.ore.subtract(1);
      owner.on("spend", action).precondition(owner.state.local.ore.atLeast(1) && owner.state.local.energy.atLeast(1), action);
      export default definePackage({ root: "full", corrections: "liveCorrections", classes: [owner] });
    `,
    expected: /support only static expressions/,
  },
  {
    title: "two stable contributions in one event",
    source: `
      const game = defineGame({ state: { global: { shipments: Sum(), railOpen: Flag() } },
      });
      const owner = deviceClass({ name: "owner", state: { local: { stock: number(1) } } });
      owner.on("deliver", sequence(game.state.global.shipments.add(1), game.state.global.railOpen.raise()));
      export default definePackage({ root: "full", corrections: "liveCorrections", classes: [owner] });
    `,
    expected: /without a merge action needs corrections: "pausedCorrectionsOnly" or a game with a partial root/,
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
