import assert from "node:assert/strict";
import { test } from "node:test";
import { enginePath } from "./pbt/harness.js";
import { properties } from "./pbt/properties.js";
import { readFixtures, runProperty } from "./pbt/run.js";

// The property-based tests of the compiler with a small budget, and their saved failures replayed
// (docs/development.md#property-based-tests-of-the-compiler). The seed is fixed, so the suite plays the same games each
// time; `npm run test:pbt` plays new ones. `TET_PBT_SUITE_RUNS` games a property (3).

const runs = Number(process.env.TET_PBT_SUITE_RUNS ?? 3);
const seed = Number(process.env.TET_PBT_SEED ?? 1);
const noEngine = enginePath() ? false : "the devices' engine is not built (TET_ENGINE)";

for (const property of properties) {
  test(`compiler property: ${property.says}`, { skip: property.engine ? noEngine : false }, async () => {
    const lines: string[] = [];
    const failed = await runProperty(property, { runs, seed, save: false, log: line => lines.push(line) });
    assert.equal(failed, undefined, lines.join("\n"));
  });
}

for (const { file, fixture } of await readFixtures()) {
  const property = properties.find(item => item.name === fixture.property);
  const skip = !property ? `no property ${fixture.property}` : property.engine ? noEngine : false;
  // A finding not fixed yet is a todo: it fails as it was found, and the suite says so without failing.
  test(`compiler property regression ${file}`, { skip, todo: fixture.known ? `known finding: ${fixture.known}` : undefined }, async () => {
    await property!.check(fixture.value as never);
  });
}
