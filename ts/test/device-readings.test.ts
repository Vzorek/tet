import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { deviceReadings } from "../analysis/device-types.js";
import { buildGame } from "../analysis/game-build.js";

const devices = new URL("../../../devices/", import.meta.url);
const source = (path: string) => readFile(new URL(path, devices), "utf8");

/** The strings of the array `name` that a header declares: `buttons{"a", "b"}`. */
function arrayOf(text: string, name: string): string[] {
  const body = new RegExp(`\\b${name}\\{([^}]*)\\}`).exec(text)?.[1];
  assert.ok(body, `${name} is declared`);
  return [...body.matchAll(/"([^"]*)"/g)].map(match => match[1]);
}

/** The names a hardware's `reading(name)` answers: the strings its body compares the name with. */
function readingNames(text: string): string[] {
  const start = text.indexOf("std::optional<std::int32_t> reading(std::string_view name) const {");
  assert.ok(start >= 0, "the hardware has reading(name)");
  const body = text.slice(start, text.indexOf("\n    }\n", start));
  return [...new Set([...body.matchAll(/"([^"]*)"/g)].map(match => match[1]))];
}

// The build checks a poll's readings by these lists (docs/screens.md#readings): each is its firmware's.
test("each board's readings are those its firmware answers", async () => {
  const logic = arrayOf(await source("logic/inputs.hpp"), "buttons");
  assert.deepEqual(deviceReadings("logic-v2.0"), logic);
  assert.deepEqual(deviceReadings("logic-v2.1"), logic);
  assert.deepEqual(deviceReadings("logic"), logic);
  assert.deepEqual(deviceReadings("robodeck"), arrayOf(await source("robodeck/inputs.hpp"), "buttons"));
  assert.deepEqual(deviceReadings("semaphore"), readingNames(await source("semaphore/main/main.cpp")));
  assert.deepEqual(deviceReadings("s3-root"), readingNames(await source("s3-root/main/main.cpp")));
  assert.deepEqual(deviceReadings("rg_box"), readingNames(await source("rg_box/main/hardware.hpp")));
  assert.deepEqual(deviceReadings("card"), []);
  assert.equal(deviceReadings("generic"), undefined);
});

test("a poll that reads a name its device type does not have is refused at the name", async () => {
  const authoring = JSON.stringify(fileURLToPath(new URL("../../games/authoring.js", import.meta.url)));
  const dir = await mkdtemp(join(tmpdir(), "tet-readings-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "game.ts"), `import { definePackage, deviceClass, physical, number } from ${authoring};
export const pack = deviceClass({ name: "pack", physical: { trigger: physical.Flag() },
  state: { local: { shots: number({ min: 0, max: 9 }, 0) } } });
pack.on("fire", pack.state.local.shots.add(1)).precondition(pack.physical.trigger.atLeast(1));
export default definePackage({ root: "full", classes: [pack],
  adapters: { pack: { semaphore: "./pack-semaphore.ts", generic: "./pack-generic.ts" } } });
`);
    const poll = (type: string, names: string) => `import { defineAdapter, definePoll } from ${authoring};
import type { pack } from "./game.js";
defineAdapter<typeof pack${type}>(game => ({ on: { sw1_clicked: () => game.events.fire() }, render() { game.state.local.shots.get(); } }));
definePoll<typeof pack>((_now, hardware) => ({ trigger: ${names} }));
`;
    // `generic` takes any name; a semaphore has sw1, sw2 and battery.
    await writeFile(join(dir, "pack-semaphore.ts"), poll(', "semaphore"', 'hardware.read("sw1") > 0 || hardware.read("sw3") > 0'));
    await writeFile(join(dir, "pack-generic.ts"), poll("", 'hardware.read("anything") > 0'));
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: {
      strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true,
    }, include: ["game.ts"] }));
    const result = await buildGame(join(dir, "tsconfig.json"), join(dir, "out"), { resourceLimit: 10_000_000 });
    assert.deepEqual(result.diagnostics.filter(item => item.code === 1004).map(item =>
      `${item.file!.fileName.replace(/^.*\//, "")}:${item.file!.getLineAndCharacterOfPosition(item.start!).line + 1} ` +
      ts.flattenDiagnosticMessageText(item.messageText, " ")), [
      'pack-semaphore.ts:4 A device of type "semaphore" has no reading "sw3": it has sw1, sw2, battery.',
    ]);
  } finally { await rm(dir, { recursive: true, force: true }); }
});
