import assert from "node:assert/strict";

/**
 * A package without its last section, the late setting of timeline events: a count, then a type and a choice per event
 * (`decode_package_index`, `package.hpp`). For a game with no late setting, which is all its callers build, that is one byte, 0; the
 * sections before it (expected hours, auto merge delay, invariants, schedule) then end the result.
 */
export function beforeLate(bytes: Buffer): Buffer {
  assert.equal(bytes.at(-1), 0, "no late setting");
  return bytes.subarray(0, -1);
}
