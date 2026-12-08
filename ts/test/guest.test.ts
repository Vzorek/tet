import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { cardLimits } from "../analysis/card-layout.js";
import { buildNativeGame } from "../analysis/native-game.js";
import { formatDiagnostic } from "../analysis/project.js";
import { encodeRuntimePackage, type RuntimePackage } from "../analysis/runtime-package.js";

const authoring = fileURLToPath(new URL("../../native/authoring.js", import.meta.url));
const header = fileURLToPath(new URL("../../../include/bricks/tet/bayou/limits.hpp", import.meta.url));
const golden = fileURLToPath(new URL("../../../test/fixtures/package-guest-golden.hex", import.meta.url));
const imports = `import { definePackage, DeviceClass, object, local, global, setup, event } from ${JSON.stringify(authoring)};\n`;

/** Golden package with a guest class, shared with the C++ decoder tests. */
export const guestGoldenPackage: RuntimePackage = {
  name: "trucks",
  revision: 3,
  requiredRoot: "full",
  remoteReconciliation: "always",
  keys: [],
  environment: [],
  classes: [
    { name: "box", singleton: false, ownerScoped: true, requiredKeys: [], logic: "B", provisions: 1 },
    {
      name: "truck", singleton: false, ownerScoped: true, requiredKeys: [], logic: "T",
      guest: { hosts: 1, ring: [0, 25, 32], statePages: 3, targets: 1, entryBytes: 8, recorded: 0b1110n },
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

test("the build's card limits are the firmware's", async () => {
  const source = await readFile(header, "utf8");
  const constants = new Map([...source.matchAll(/inline constexpr std::size_t (\w+) = (\d+);/g)]
    .map(([, name, value]) => [name, Number(value)]));
  const models = source.match(/card_model_pages\{([\d, ]+)\}/)![1].split(",").map(Number);
  assert.deepEqual({
    firstPage: constants.get("card_first_page"),
    models,
    configPages: constants.get("card_config_pages"),
    ring: constants.get("card_ring"),
    entryBytes: constants.get("card_entry_bytes"),
  }, cardLimits);
});

async function build(source: string) {
  const dir = await mkdtemp(join(tmpdir(), "tet-guest-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({
      compilerOptions: { strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true },
      include: ["game.ts"],
    }));
    await writeFile(join(dir, "game.ts"), imports + source);
    const output = join(dir, "out");
    const result = await buildNativeGame(join(dir, "tsconfig.json"), output, { backend: "runtime", timeoutMs: 0 });
    const report = result.diagnostics.map(item => formatDiagnostic(item)).join("");
    const bytes = result.files.length ? await readFile(join(output, "package.bin")) : undefined;
    return { report, bytes };
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
}

const box = `export const box = new DeviceClass("box", { state: object({ served: local.number(0) }) });\n`;

function truck(fields: string, events: string, options = `{ hosts: ["box"] }`, root = `"full", remoteReconciliation: "always"`) {
  return box + `export const truck = new DeviceClass("truck", { state: object({ ${fields} }) }, { guest: ${options} });\n` +
    events + `\nexport default definePackage({ root: ${root}, classes: [box, truck] });\n`;
}

const cargo = `cargo: local.number({ min: 0, max: 20 }, 0)`;
const loadEvent = `const load = event.capture({ amount: event.u32(1, 5) });
const loaded = truck.state.cargo.add(load.amount);
truck.registerEvent("load", load, truck.state.cargo.atLeast(0), loaded, loaded);`;

test("the build computes a card layout per model and emits it with class flag b2", async () => {
  const { report, bytes } = await build(truck(`${cargo}, visits: local.GCounter()`,
    `${loadEvent}\ntruck.registerEvent("visit", truck.state.visits.add(1));`));
  assert.ok(bytes, report);
  const name = bytes.indexOf(Buffer.from("truck"));
  // str16 name, then flags: owner scoped and guest.
  assert.equal(bytes[name + 5], 0b110);
  const layout = bytes.subarray(name + 6, name + 6 + 18);
  // Header 6 + two slots of 1 state page + 1 target + 4 = 18 pages; entries of a code byte and a u8 amount, 2 bytes,
  // in 1 page + 2 = 3 pages. NTAG213 has 35 pages from page 5, 215 has 125, 216 has 221; at most 32 entries.
  assert.deepEqual([...layout.subarray(0, 10)], [1, 0, 0, 0, 5, 32, 32, 1, 1, 2]);
  assert.equal(layout.readBigUInt64LE(10), 0b11n);

  // The example truck's 8-byte entries take 4 pages: 25 fit an NTAG215, too few an NTAG213.
  const wide = await build(truck(`${cargo}, a: local.number(0), b: local.number(0), visits: local.GCounter()`,
    `const load = event.capture({ amount: event.u32(1, 5), box: event.device() });
truck.registerEvent("load", load, truck.state.cargo.atLeast(0), truck.state.cargo.add(load.amount), truck.state.cargo.add(load.amount));`));
  assert.ok(wide.bytes, wide.report);
  const at = wide.bytes.indexOf(Buffer.from("truck")) + 6;
  assert.deepEqual([...wide.bytes.subarray(at + 4, at + 10)], [0, 25, 32, 3, 1, 8]);
});

test("the build refuses guest classes that do not fit a card or a host", async () => {
  const refused = async (source: string, message: RegExp) => {
    const { report, bytes } = await build(source);
    assert.equal(bytes, undefined, report);
    assert.match(report, message);
  };
  await refused(truck(cargo, `const wide = event.capture({ a: event.u32(0, 1), b: event.u32(0, 1e9), c: event.u32(0, 1e9), d: event.u32(0, 1e9), e: event.u32(0, 1e9) });
truck.registerEvent("wide", wide, truck.state.cargo.atLeast(0), truck.state.cargo.add(wide.a), truck.state.cargo.add(wide.a));`),
  /records 17 bytes; a card event holds at most 16/);
  await refused(truck(`${cargo}, visits: local.GCounter()`, `truck.registerEvent("visit", truck.state.visits.add(1));`,
    `{ hosts: ["box"], stateOnly: ["visit"] }`), /contributes to a monotonic field/);
  await refused(truck(cargo, loadEvent, `{ hosts: ["box"], stateOnly: ["nope"] }`), /stateOnly names unknown event truck.nope/);
  await refused(truck(cargo, loadEvent, `{ hosts: ["ghost"] }`), /host "ghost" is not a device class/);
  await refused(truck(cargo, loadEvent, `{ hosts: ["truck"] }`), /host "truck" is itself a guest class/);
  await refused(truck(cargo, loadEvent, `{ hosts: [] }`), /at least one host class/);
  await refused(truck(cargo, loadEvent, `{ hosts: ["box"] }`, `"partial"`), /error GAME1011: A game with a partial root cannot have guest class "truck": guests report through a full root/);
  await refused(truck(`score: global.number(0)`, ""), /is global; a guest has no radio/);
});

test("a host class provisions one guest class that lists it and reads no setup row", async () => {
  const refused = async (source: string, message: RegExp) => {
    const { report, bytes } = await build(source);
    assert.equal(bytes, undefined, report);
    assert.match(report, new RegExp(`error GAME1005: ${message.source}`));
  };
  const team = `team: local.number({ min: 0, max: 3 }, setup.fromBundle("team"))`;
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
  await refused(truck(cargo, `${loadEvent}\nexport const depot = new DeviceClass("depot", { state: object({ n: local.number(0) }) });
depot.provisions(truck);`).replace("classes: [box, truck]", "classes: [box, depot, truck]"), /Guest class truck does not list depot/);
});
