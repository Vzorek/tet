import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { buildGame } from "../analysis/game-build.js";
import { formatDiagnostic } from "../analysis/project.js";
import { encodeRuntimePackage, type RuntimePackage } from "../analysis/runtime-package.js";

const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));
const golden = fileURLToPath(new URL("../../../test/fixtures/package-guest-golden.hex", import.meta.url));
const imports = `import { definePackage, deviceClass, setup, event, GCounter, number } from ${JSON.stringify(authoring)};\n`;

/** Golden package with a guest class, shared with the C++ decoder tests. */
export const guestGoldenPackage: RuntimePackage = {
  name: "trucks",
  revision: 3,
  requiredRoot: "full",
  abi: 2,
  keys: [],
  environment: [],
  classes: [
    { name: "box", singleton: false, ownerScoped: true, requiredKeys: [], logic: "B", provisions: 1 },
    {
      name: "truck", singleton: false, ownerScoped: true, requiredKeys: [], logic: "T",
      guest: { hosts: 1, statePages: 4 },
    },
  ],
  adapters: [
    { className: "truck", deviceType: "reader", code: "t" },
    { className: "box", deviceType: "reader", code: "b" },
  ],
};

test("a guest class's card layout matches the shared golden bytes", async () => {
  const bytes = Buffer.from(encodeRuntimePackage(guestGoldenPackage));
  if (process.env.TET_UPDATE_GOLDEN) await writeFile(golden, bytes.toString("hex") + "\n");
  assert.equal(bytes.toString("hex"), (await readFile(golden, "utf8")).trim());
});

async function build(source: string, files: Record<string, string> = {}) {
  const dir = await mkdtemp(join(tmpdir(), "tet-guest-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({
      compilerOptions: { strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true },
      include: ["game.ts"],
    }));
    await writeFile(join(dir, "game.ts"), imports + source);
    for (const [name, text] of Object.entries(files)) await writeFile(join(dir, name), text);
    const output = join(dir, "out");
    const result = await buildGame(join(dir, "tsconfig.json"), output, { resourceLimit: 0 });
    const report = result.diagnostics.map(item => formatDiagnostic(item)).join("");
    const bytes = result.files.length ? await readFile(join(output, "package.bin")) : undefined;
    return { report, bytes };
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
}

const box = `export const box = deviceClass({ name: "box", state: { local: { served: number(0) } } });\n`;

function truck(fields: string, events: string, root = `"full"`, meet = "truck.onEnter(box, () => []);") {
  return box + `export const truck = deviceClass({ name: "truck", guest: true, state: { ${/^(global|neighborhood): /.test(fields) ? fields : `local: { ${fields} }`} } });\n` +
    events + `\n${meet}\nexport default definePackage({ root: ${root}, classes: [box, truck] });\n`;
}

const cargo = `cargo: number({ min: 0, max: 20 }, 0)`;
const loadEvent = `const load = truck.input("load", { amount: event.u32(1, 5) });
const loaded = truck.state.local.cargo.add(load.amount);
truck.on(load, loaded).precondition(truck.state.local.cargo.atLeast(0));`;

test("the build emits a guest class's card layout with class flag b2", async () => {
  const { report, bytes } = await build(truck(`${cargo}, a: number(0), visits: GCounter()`,
    `${loadEvent}\ntruck.on("visit", truck.state.local.visits.add(1));`));
  assert.ok(bytes, report);
  const name = bytes.indexOf(Buffer.from("truck"));
  // str16 name, then flags: owner scoped and guest; then the host mask and 3 state pages: a u8, a u32 and the counter's
  // own u32 component.
  assert.equal(bytes[name + 5], 0b110);
  assert.deepEqual([...bytes.subarray(name + 6, name + 11)], [1, 0, 0, 0, 3]);
});

test("the build refuses guest classes that do not fit a card or a host", async () => {
  const refused = async (source: string, message: RegExp) => {
    const { report, bytes } = await build(source);
    assert.equal(bytes, undefined, report);
    assert.match(report, message);
  };
  await refused(truck(cargo, loadEvent, `"full"`, "truck.onEnter(truck, () => []);"), /"truck" is itself a guest class/);
  await refused(truck(cargo, loadEvent, `"full"`, ""), /Guest class "truck" has no host/);
  // Under either kind of root, and under "always", a guest class builds; its events take no merge
  // action, as no root replays a visit.
  assert.ok((await build(truck(cargo, loadEvent, `"partial"`))).bytes);
  const always = `"full", remoteReconciliation: "always"`;
  const alwaysBuilt = await build(truck(cargo, loadEvent, always));
  assert.ok(alwaysBuilt.bytes, alwaysBuilt.report);
  await refused(truck(cargo, loadEvent.replace("atLeast(0));", "atLeast(0), loaded);"), always),
    /A guest's event takes no merge action/);
  await refused(truck(`global: { score: number(0) }`, ""), /is global; a guest has no radio/);
});

test("a guest's hosts are the classes with an onEnter between them, either way", async () => {
  for (const meet of ["truck.onEnter(box, () => []);", "box.onEnter(truck, () => []);"]) {
    const { report, bytes } = await build(truck(cargo, loadEvent, `"full"`, meet));
    assert.ok(bytes, report);
    assert.match(report, /GAME1022: Guest class "truck" is hosted by "box"/);
    assert.deepEqual([...bytes.subarray(bytes.indexOf(Buffer.from("truck")) + 6).subarray(0, 4)], [1, 0, 0, 0]);
  }
});

test("a class meets its guests only on device types that host cards", async () => {
  const on = (type: string, deviceTypes = "") => truck(cargo, loadEvent).replace("classes: [box, truck]",
    `classes: [box, truck], adapters: { box: { ${type}: "./adapter.ts" } }${deviceTypes}`);
  const refusal = /A card cannot visit a device of type "semaphore": guest class "truck" needs a host that hosts nfc, and class "box" hosts it there/;
  assert.match((await build(on("semaphore"))).report, refusal);
  for (const source of [on("rg_box"), on("generic"), on("semaphore", `, deviceTypes: { semaphore: { hosts: ["nfc"] } }`)]) {
    assert.doesNotMatch((await build(source)).report, /cannot visit/);
  }
  assert.match((await build(on("semaphore", `, deviceTypes: { semaphore: { hosts: ["wifi"] } }`))).report, /not assignable|hosts "nfc"/);
});

test("a guest's device adapter names the events of its host's screen, a host's those of the device", async () => {
  const source = truck(cargo, `truck.on("load", truck.state.local.cargo.add(1)); truck.on("unload", truck.state.local.cargo.subtract(1));`)
    .replace("classes: [box, truck]", `classes: [box, truck],
      adapters: { box: { rg_box: "./box.ts" }, truck: { rg_box: "./truck.ts" } }`);
  const adapter = (on: string, card = "") => `import { defineAdapter } from ${JSON.stringify(authoring)};
defineAdapter<any>(game => ({ on: { ${on} }, render: () => JSON.stringify({ rg_box: 1, title: ""${card} }) }));\n`;
  const plan = `, card: [{ try: ["unload", "load"] }]`, load = `load: () => game.events.load(), unload: () => game.events.unload()`;
  const good = await build(source, { "box.ts": adapter("", plan), "truck.ts": adapter(load) });
  assert.ok(good.bytes, good.report);
  const bad = await build(source, { "box.ts": adapter("load: () => {}", plan), "truck.ts": adapter(load) });
  assert.match(bad.report, /Device adapter box:rg_box: this device type has no hardware event "load"/);
});

test("a device class's name is unique in its game, listed or not", async () => {
  const other = (listed: string) => `export const box = deviceClass({ name: "box", state: {} });
export const crate = deviceClass({ name: "box", state: {} });
export default definePackage({ root: "full", classes: [${listed}] });\n`;
  for (const listed of ["box, crate", "box", "crate"]) {
    const { report, bytes } = await build(other(listed));
    assert.equal(bytes, undefined);
    assert.match(report, /Two device classes are named "box", at game\.ts:2 and game\.ts:3/);
  }
});

test("a host class provisions one guest class it hosts that reads no setup row", async () => {
  const refused = async (source: string, message: RegExp) => {
    const { report, bytes } = await build(source);
    assert.equal(bytes, undefined, report);
    assert.match(report, new RegExp(`error GAME1005: ${message.source}`));
  };
  const team = `team: number(setup.number({ min: 0, max: 3 }))`;
  const { report, bytes } = await build(truck(cargo, `${loadEvent}\nbox.provisions(truck);`));
  assert.ok(bytes, report);
  // The box's flags gain b6 and, after its class flags' sections, the truck's class index.
  const box = bytes.indexOf(Buffer.from("\x03\x00box"));
  assert.equal(bytes[box + 5], 0b100_0010);
  assert.equal(bytes[box + 6], 1);
  // A setup row may give a listed card its values; a card no row names has none.
  assert.ok((await build(truck(`${cargo}, ${team}`, loadEvent))).bytes);
  await refused(truck(`${cargo}, ${team}`, `${loadEvent}\nbox.provisions(truck);`), /Guest class truck reads a setup row/);
  await refused(truck(cargo, `${loadEvent}\nbox.provisions(box);`), /box is no guest class/);
  await refused(truck(cargo, `${loadEvent}\nbox.provisions(truck);\nbox.provisions(truck);`), /Host class box provisions at most one/);
  await refused(truck(cargo, `${loadEvent}\nexport const depot = deviceClass({ name: "depot", state: { local: { n: number(0) } } });
depot.provisions(truck);`).replace("classes: [box, truck]", "classes: [box, depot, truck]"), /Guest class truck has no onEnter with depot/);
});
