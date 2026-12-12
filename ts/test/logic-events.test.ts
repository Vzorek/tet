import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { test } from "node:test";
import { deviceEvents, logicEvents } from "../analysis/device-types.js";

// The Logic boards' events (docs/devices.md): the build's list is the firmware's, both checked against
// test/fixtures/logic-events.txt, which test/logic_inputs_tests.cpp compares with devices/logic/inputs.hpp. A line is an
// event's name, then each of its parameters as `<name>:<type>`.
const fixture = new URL("../../../test/fixtures/logic-events.txt", import.meta.url);

test("The Logic boards' events are the firmware's: each button's gestures and each cross's chord with its buttons", async () => {
  const expected = (await readFile(fixture, "utf8")).trimEnd().split("\n");
  const lines = Object.entries(logicEvents).map(([name, parameters]) =>
    [name, ...Object.entries(parameters).map(([parameter, type]) => `${parameter}:${type}`)].join(" "));
  assert.deepEqual(lines, expected);
  assert.equal(lines.length, 62);
  assert.deepEqual(logicEvents.left_up_pressed, {});
  assert.deepEqual(logicEvents.right_enter_hold_ended, {});
  assert.deepEqual(logicEvents.left_chord, { buttons: "u8" });
  assert.deepEqual(logicEvents.right_chord, { buttons: "u8" });
  assert.ok(!("left_up" in logicEvents), "a button's name is its reading, not an event");
  assert.ok(!("left_chord_up_down" in logicEvents), "a chord is one event, its buttons a parameter");
  assert.deepEqual(deviceEvents("logic-v2.0"), logicEvents);
  assert.deepEqual(deviceEvents("logic-v2.1"), logicEvents);
});
