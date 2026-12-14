import assert from "node:assert/strict";
import { test } from "node:test";
import { probeAdapter } from "../analysis/adapter-bundle.js";
import { contextLimits, contextProblem } from "../analysis/adapter-core.js";

// A device adapter's `context`, its render's `ctx` (docs/screens.md#context): the bundle's probe records what the shim
// gave `renderer`, and the build checks it and the source's uses of `ctx`.
const binding = `__mjaculusModules["tet-bayou"]`;
const adapter = (context: string) => `${binding}.adapter({}); ${binding}.renderer(function () {}, {}, ${context});`;

test("a context of numbers, booleans and short strings passes the probe; anything else is refused", () => {
  assert.equal(probeAdapter(adapter(`{ presses: 0, open: false, last: "" }`)), undefined);
  assert.equal(probeAdapter(adapter("undefined")), undefined);
  assert.match(probeAdapter(adapter(`{ cells: [1, 2] }`)) ?? "", /context key "cells" starts as object/);
  assert.match(probeAdapter(adapter(`{ none: null }`)) ?? "", /context key "none" starts as null/);
  assert.match(probeAdapter(adapter(`{ name: "${"x".repeat(contextLimits.stringBytes + 1)}" }`)) ?? "",
    /over 32 bytes/);
  const keys = Array.from({ length: contextLimits.keys + 1 }, (_, i) => `k${i}: 0`).join(", ");
  assert.match(probeAdapter(adapter(`{ ${keys} }`)) ?? "", /33 keys, at most 32/);
});

test("a use of ctx must name a declared key and write a value of its kind", () => {
  const json = JSON.stringify({ presses: 0, last: "" });
  assert.equal(contextProblem(json, [{ name: "presses", kind: "number" }, { name: "last" }]), undefined);
  assert.match(contextProblem(json, [{ name: "cursor" }]) ?? "", /no key "cursor": it declares presses, last/);
  assert.match(contextProblem(json, [{ name: "last", kind: "number" }]) ?? "", /"last" is a string, but is given a number/);
  assert.match(contextProblem("{}", [{ name: "presses" }]) ?? "", /it declares none/);

  // A use in an adapter object of its own is checked against that object's context, not the bundle's.
  const own = new Map([["details", "boolean" as const]]);
  assert.equal(contextProblem("{}", [{ name: "details", kind: "boolean", declared: own }]), undefined);
  assert.match(contextProblem("{}", [{ name: "details", kind: "number", declared: own }]) ?? "", /is a boolean/);
});
