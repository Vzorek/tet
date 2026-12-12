import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { test } from "node:test";
import { deviceEvents, logicEvents } from "../analysis/device-types.js";

// The Logic boards' events (docs/devices.md): the build's list is the firmware's, both checked against
// test/fixtures/logic-events.txt, which test/logic_inputs_tests.cpp compares with devices/logic/inputs.hpp.
const fixture = new URL("../../../test/fixtures/logic-events.txt", import.meta.url);

test("The Logic boards' events are the firmware's: each button's gestures and each cross's chords", async () => {
  const expected = (await readFile(fixture, "utf8")).trimEnd().split("\n");
  assert.deepEqual(logicEvents, expected);
  assert.equal(logicEvents.length, 112);
  assert.ok(logicEvents.includes("left_up_pressed") && logicEvents.includes("right_enter_hold_ended"));
  assert.ok(logicEvents.includes("left_chord_up_down") && logicEvents.includes("right_chord_up_down_left_right_enter"));
  assert.ok(!logicEvents.includes("left_up"), "a button's name is its reading, not an event");
  assert.deepEqual(deviceEvents("logic-v2.0"), logicEvents);
  assert.deepEqual(deviceEvents("logic-v2.1"), logicEvents);
});
