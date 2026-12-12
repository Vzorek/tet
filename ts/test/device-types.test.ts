import assert from "node:assert/strict";
import { test } from "node:test";
import { probeAdapter } from "../analysis/adapter-bundle.js";
import { deviceEvents } from "../analysis/device-types.js";

// The semaphore's events are its firmware's (devices/semaphore/main/main.cpp, `ConsoleHardware::Events`): the console's
// two, each gesture of the bricks buttons component for SW1 and SW2, and a click of both.
test("a semaphore adapter can name its buttons' gestures, by the firmware's names", () => {
  const gestures = ["pressed", "released", "clicked", "double_clicked", "hold_started", "hold_ended"];
  assert.deepEqual(deviceEvents("semaphore"),
    ["tap", "light", ...gestures.map(item => `sw1_${item}`), ...gestures.map(item => `sw2_${item}`), "both_clicked"]);

  const binding = `__mjaculusModules["tet-bayou"]`;
  const adapter = (on: string) => `${binding}.adapter({ ${on}: function () {} }); ${binding}.renderer(function () {});`;
  assert.equal(probeAdapter(adapter("sw1_double_clicked"), 1000, deviceEvents("semaphore")), undefined);
  assert.equal(probeAdapter(adapter("both_clicked"), 1000, deviceEvents("semaphore")), undefined);
  assert.match(probeAdapter(adapter("button"), 1000, deviceEvents("semaphore")) ?? "", /has no hardware event "button"/);
});
