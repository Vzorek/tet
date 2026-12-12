import assert from "node:assert/strict";
import { access, readdir, readFile } from "node:fs/promises";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { probeAdapter } from "../analysis/adapter-bundle.js";
import { canBeRoot, deviceEvents, rootKinds } from "../analysis/device-types.js";

const devices = fileURLToPath(new URL("../../../devices", import.meta.url));

// The semaphore's events are its firmware's (devices/semaphore/main/main.cpp, `ConsoleHardware::Events`): the console's
// two, each gesture of the bricks buttons component for SW1 and SW2, and `chord`, a click of both, with its mask `buttons`.
test("a semaphore adapter can name its buttons' gestures, by the firmware's names", () => {
  const gestures = ["pressed", "released", "clicked", "double_clicked", "hold_started", "hold_ended"];
  const events = deviceEvents("semaphore")!;
  assert.deepEqual(Object.keys(events),
    ["tap", "light", ...gestures.map(item => `sw1_${item}`), ...gestures.map(item => `sw2_${item}`), "chord"]);
  assert.deepEqual(events.chord, { buttons: "u8" });
  assert.deepEqual(events.sw1_clicked, {});

  const binding = `__mjaculusModules["tet-bayou"]`;
  const adapter = (on: string) => `${binding}.adapter({ ${on}: function () {} }); ${binding}.renderer(function () {});`;
  assert.equal(probeAdapter(adapter("sw1_double_clicked"), 1000, Object.keys(events)), undefined);
  assert.equal(probeAdapter(adapter("chord"), 1000, Object.keys(events)), undefined);
  assert.match(probeAdapter(adapter("both_clicked"), 1000, Object.keys(events)) ?? "", /has no hardware event "both_clicked"/);
  assert.match(probeAdapter(adapter("button"), 1000, Object.keys(events)) ?? "", /has no hardware event "button"/);
});

test("each board's roots are its device.json's", async () => {
  const folders = [];
  for (const entry of await readdir(devices, { withFileTypes: true }))
    if (entry.isDirectory() && await access(join(devices, entry.name, "device.json")).then(() => true, () => false))
      folders.push(entry);
  assert.ok(folders.length >= 6);
  for (const folder of folders) {
    const meta = JSON.parse(await readFile(join(devices, folder.name, "device.json"), "utf8"));
    assert.deepEqual(rootKinds(folder.name), meta.root, folder.name);
  }
});

test("a full root is an s3-root alone, or any board as the gateway of a computer", () => {
  assert.ok(canBeRoot("s3-root", "full"));
  assert.ok(!canBeRoot("semaphore", "full"));
  assert.ok(!canBeRoot("rg_box", "full"));
  for (const type of ["semaphore", "logic-v2.0", "logic-v2.1", "robodeck", "s3-root", "rg_box"])
    assert.ok(canBeRoot(type, "full", true), type);
  assert.ok(canBeRoot("rg_box", "partial"));
  assert.ok(!canBeRoot("card", "partial"));
});
