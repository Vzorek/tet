import assert from "node:assert/strict";
import { mkdtemp, readFile, readdir, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { buildNativeGame, type NativeBuildResult } from "../analysis/native-game.js";
import { formatDiagnostic } from "../analysis/project.js";

function reports(result: NativeBuildResult): string {
  return result.diagnostics.map(diagnostic => formatDiagnostic(diagnostic)).join("");
}

const workloads = [
  {
    name: "survival", owner: 0, event: "explore", milestone: "reportMappedRoute",
    recorded: [[2, 1, 8, 1, 1], [3, 0, 10, 2, 2]],
    random: [[1, 2, 6, 3]], words: 4, actions: 7,
  },
  {
    name: "territory", owner: 2, event: "fabricate", milestone: "reportShipment",
    recorded: [[2, 1, 16, 1, 1], [3, 0, 10, 2, 2]],
    random: [[1, 1, 3, 1]], words: 4, actions: 4,
  },
  {
    name: "quest", owner: 0, event: "completeQuest", milestone: "recordQuest",
    recorded: [[2, 1, 12, 1, 1], [3, 0, 10, 21, 2], [4, 0, 5, 1, 23], [5, 0, 20, 1, 24]],
    random: [[1, 1, 4, 3]], words: 25, actions: 49,
  },
] as const;

for (const workload of workloads) {
  test(`lowers the ${workload.name} workload with scoped setup and replay effects`, async () => {
    const generated = await mkdtemp(join(tmpdir(), `tet-stress-${workload.name}-`));
    const project = fileURLToPath(new URL(
      `../../native/stress-games/${workload.name}/tsconfig.json`, import.meta.url,
    ));
    try {
      const result = await buildNativeGame(project, generated);
      const diagnosticText = reports(result);
      assert.equal(result.files.length, 2, diagnosticText);
      assert.match(diagnosticText, new RegExp(`warning GAME100[13]: ${workload.event} ->`));
      assert.doesNotMatch(diagnosticText, /error /);

      const header = await readFile(join(generated, "game.hpp"), "utf8");
      const registration = await readFile(join(generated, "game.js"), "utf8");
      const { default: data } = await import(`data:text/javascript,${encodeURIComponent(registration)}`);
      assert.equal(data.bundleKeyCount, 3);
      assert.equal(data.classes.length, 3);
      const [player, root, station] = data.classes;
      assert.deepEqual(data.classes.map((entry: { singleton: number }) => entry.singleton), [0, 1, 0]);
      const sharedTargets = root.targetBindings.filter((binding: number[]) => binding[2] === 4);
      assert.equal(sharedTargets.length, 3);
      assert.deepEqual(player.targetBindings.slice(0, 3), sharedTargets);
      assert.deepEqual(station.targetBindings.slice(0, 3), sharedTargets);

      for (const entry of data.classes) {
        const stateFields = [...entry.fieldBindings, ...entry.targetBindings]
          .filter(binding => binding[0] === entry.code && binding[3] === 2);
        assert.ok(stateFields.length >= 12);
        assert.ok(entry.operations.length >= 15 && entry.operations.length <= 30);
        assert.ok(entry.setup.some((field: number[]) => field[3] === 3), "bundle row");
      }
      assert.ok(player.setup.some((field: number[]) => field[3] === 2), "seeded setup row");
      assert.deepEqual(
        [...new Set<number>(player.fieldBindings.map((binding: number[]) => binding[2]))].sort(),
        [1, 2, 3],
      );

      const owner = data.classes[workload.owner];
      const operationCode = (name: string) => {
        const symbol = header.match(new RegExp(`operation_${name} = (\\d+)u`));
        assert.ok(symbol, name);
        return Number(symbol[1]);
      };
      const operation = owner.operations[operationCode(workload.event) - 1];
      assert.equal(operation[2].length, workload.actions);
      assert.equal(operation[2][0][1], 2, "admitted event debits the full cost");
      assert.equal(operation[3][0][1], 3, "replay clamps the debit");
      assert.deepEqual(operation[3].slice(1), operation[2].slice(1), "replay retains delivered effects");
      assert.deepEqual(operation[5].filter((capture: number[]) => capture.length === 5), workload.recorded);
      assert.deepEqual(operation[5].filter((capture: number[]) => capture.length === 4), workload.random);
      assert.equal(operation[6], 1, "local admission checks dependency");
      assert.match(header, new RegExp(`event_payload_words = ${workload.words};`));

      const milestone = owner.operations[operationCode(workload.milestone) - 1];
      assert.ok(milestone[4][0] >= 1 && milestone[4][0] <= sharedTargets.length);
      assert.equal(milestone[4][1], 1);
    } finally {
      await rm(generated, { recursive: true, force: true });
    }
  });
}

const authoring = fileURLToPath(new URL("../../native/authoring.js", import.meta.url));
const projectConfig = {
  compilerOptions: { strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true },
  include: ["game.ts"],
};

async function buildScenario(source: string, check: (result: NativeBuildResult) => void): Promise<void> {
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
    const result = await buildNativeGame(config, temp);
    check(result);
    if (result.files.length === 0) {
      const remaining = await readdir(temp);
      assert.ok(!remaining.includes("game.hpp") && !remaining.includes("game.js"));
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

test("accepts 32 scalar fields, targets, events and predicates in the same class", async () => {
  await buildScenario(fullClass(32, 32), result => {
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

test("accepts 24 recorded words, 32 capture names, 64 elements, and 64 updates together", async () => {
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
  { title: "33 targets", source: fullClass(1, 1, 33), expected: /32 monotonic fields/ },
  { title: "33 events", source: fullClass(1, 33), expected: /At most 32 events/ },
  {
    title: "25 recorded words",
    source: captureScenario("cost: event.u32(1, 12), contents: event.list(23, event.u32(0, 10)), reward: event.u32(0, 20)"),
    expected: /At most 24 recorded input words/,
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
      assert.match(reports(result), /error GAME10(03|11)/);
      assert.match(reports(result), expected);
    });
  });
}
