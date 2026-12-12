import assert from "node:assert/strict";
import { access, readdir, readFile } from "node:fs/promises";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { canBeRoot, rootKinds } from "../analysis/device-types.js";

const devices = fileURLToPath(new URL("../../../devices", import.meta.url));

test("each board's roots are its device.json's", async () => {
  const folders = [];
  for (const entry of await readdir(devices, { withFileTypes: true }))
    if (entry.isDirectory() && await access(join(devices, entry.name, "device.json")).then(() => true, () => false))
      folders.push(entry);
  assert.ok(folders.length >= 4);
  for (const folder of folders) {
    const meta = JSON.parse(await readFile(join(devices, folder.name, "device.json"), "utf8"));
    assert.deepEqual(rootKinds(folder.name), meta.root, folder.name);
  }
});

test("a full root is an s3-root alone, or a semaphore or logic2 with a computer", () => {
  assert.ok(canBeRoot("s3-root", "full"));
  assert.ok(!canBeRoot("semaphore", "full"));
  assert.ok(canBeRoot("semaphore", "full", true));
  assert.ok(canBeRoot("logic2", "full", true));
  assert.ok(!canBeRoot("rg_box", "full", true));
  assert.ok(canBeRoot("rg_box", "partial"));
  assert.ok(!canBeRoot("card", "partial"));
});
