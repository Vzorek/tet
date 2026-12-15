// What must never happen on the bench: a board erased as a type it is not, or a program lost that was not Tet's. On what benchd and esptool
// print (fixtures/, as recorded, without anybody's names and numbers) and on benches that may come.
import assert from "node:assert/strict";
import { mkdir, mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { parseClaim } from "./bench.mjs";
import { benchBuild } from "./esptool.mjs";
import { appPartitions, claimTags, imageIdentity, judge, named, parseBenches, parseChip } from "./identify.mjs";
import { image, partitions } from "./simulated/table.mjs";

const fixture = (name) => readFile(new URL(`fixtures/${name}.txt`, import.meta.url), "utf8");
const benches = parseBenches(await fixture("benches"));
const [c3, , devkit, nxp] = benches;
const s3 = parseChip(await fixture("chip-s3"));
const bench = (name, text, ...tags) => ({ name, state: "free", free: true, tags, text });
const s3Tags = ["arch=xtensa", "console=uart", "flash=16mb", "psram=octal", "soc=esp32s3"];

test("benches are read with what is in use", () => {
  assert.deepEqual(benches.map(({ name, free }) => [name, free]), [["c3-1", true], ["c3-2", false], ["esp32s3-n16r8", true], ["nxp-mcxn947", true]]);
  assert.ok(devkit.tags.includes("psram=octal") && devkit.tags.includes("soc=esp32s3"));
  assert.match(devkit.text, /^ESP32-S3-DevKitC-1 N16R8/);
  assert.equal(c3.text, "ESP32-C3 board 1 on bench");
});

test("a claim gives its lease, its console and the notes", async () => {
  const { lease, slots } = parseClaim(await fixture("claim"));
  assert.equal(lease, 2);
  assert.equal(slots.a.path, "/run/benchd/tet-boards/c0-l2/a/console");
  assert.match(slots.a.notes, /identified by the operator/);
});

test("chips are read", async () => {
  assert.deepEqual(s3, { chip: "esp32s3", flash: 16, psram: 8, mac: "0200000000b1" });
  assert.deepEqual(parseChip(await fixture("chip-c3")), { chip: "esp32c3", flash: 4, psram: 0, mac: "0200000000a1" });
  assert.deepEqual(parseChip(await fixture("chip-esp32")), { chip: "esp32", flash: 4, psram: 0, mac: "0200000000c1" });
  assert.deepEqual(parseChip("A fatal error occurred: Failed to connect"), { chip: null, flash: null, psram: 0, mac: null });
});

test("benches say which board they are", () => {
  assert.deepEqual(benches.map((one) => named(one)), [["semaphore"], ["semaphore"], ["s3-root"], []]);
  assert.deepEqual(named(bench("x", "RoboticsBrno Logic v2.1", ...s3Tags)), ["logic-v2.1"]);
  assert.deepEqual(named(bench("x", "Logic 2.0 board", ...s3Tags)), ["logic-v2.0"]);
  assert.deepEqual(named(bench("x", "RoboticsBrno Logic", ...s3Tags)), ["logic-v2.0", "logic-v2.1"]);
  assert.deepEqual(named(bench("x", "ESP32-S3 with a logic analyzer on its pins", ...s3Tags)), []);
  assert.deepEqual(named(bench("x", "RoboDeck with the Saturn N16R8", ...s3Tags)), ["robodeck"]);
  assert.deepEqual(named(bench("x", "rg_box, reader and display", "soc=esp32")), ["rg_box"]);
  assert.deepEqual(named(bench("x", "some ESP32-S3", ...s3Tags)), []);
});

test("a claim can only give what was asked for", () => {
  assert.deepEqual(claimTags(benches, "semaphore"), { tags: ["soc=esp32c3"], count: 1 });
  assert.deepEqual(claimTags(benches, "s3-root"), { tags: ["soc=esp32s3"], count: 1 });
  assert.match(claimTags(benches, "robodeck").why, /no bench says/);

  // Three boards of one chip: told apart by a tag of their own, refused without one, whether or not the others are in use.
  const logic = bench("logic", "Logic v2.1", ...devkit.tags), deck = bench("deck", "RoboDeck", ...devkit.tags, "board=robodeck");
  assert.deepEqual(claimTags([...benches, deck], "robodeck").tags, ["soc=esp32s3", "board=robodeck"]);
  assert.match(claimTags([...benches, deck, logic], "s3-root").why, /fit other boards too/);
  assert.match(claimTags([...benches, { ...logic, free: false, state: "held" }], "s3-root").why, /fit other boards too/);
  assert.deepEqual(claimTags([devkit, bench("logic", "Logic v2.1", "arch=xtensa", "console=uart", "soc=esp32s3")], "s3-root").tags, ["soc=esp32s3", "family=esp32"]);
  assert.ok(claimTags(benches.map((one) => ({ ...one, free: false, state: "held" })), "semaphore").busy);
  // Another chip's board is never among them.
  for (const type of ["semaphore", "s3-root", "rg_box", "logic-v2.0", "logic-v2.1", "robodeck"])
    assert.ok(!(claimTags(benches, type).tags ?? []).some((tag) => nxp.tags.includes(tag)), type);
});

test("what was read agrees with what was asked, or the board is left alone", () => {
  const ok = (type, found) => judge(type, found).ok;
  const root = { bench: devkit, chip: s3 };
  assert.deepEqual(judge("s3-root", { ...root, projects: ["esp32s3-bus-tool"] }), { ok: true, save: true, why: [] });
  assert.deepEqual(judge("s3-root", { ...root, projects: ["s3-root"] }), { ok: true, save: false, why: [] });
  // Blank, or with nothing that can be read: kept as well.
  assert.equal(judge("s3-root", root).save, true);
  assert.equal(judge("s3-root", { ...root, projects: ["s3-root", "?"] }).save, true);

  assert.match(judge("robodeck", root).why.join(), /its bench says it is a s3-root/);
  assert.ok(!ok("semaphore", root), "another chip");
  assert.ok(!ok("s3-root", { ...root, chip: { ...s3, psram: 0 } }), "a module without its PSRAM");
  assert.ok(!ok("s3-root", { ...root, chip: { ...s3, flash: 4 } }), "a smaller flash");
  assert.ok(!ok("s3-root", { ...root, chip: parseChip("") }), "a chip that did not answer");
  assert.ok(!ok("s3-root", { ...root, notes: "This one is in the RoboDeck." }), "notes that name two boards");
  assert.match(judge("s3-root", { ...root, projects: ["robodeck"] }).why.join(), /runs the firmware of a robodeck/);

  const deck = { bench: bench("deck", "RoboDeck", ...s3Tags), chip: s3 };
  assert.ok(ok("robodeck", deck));
  assert.ok(!ok("robodeck", { ...deck, status: { capability: "full" } }), "its console is an s3-root's");

  // A Logic that does not say which: a person reads it, by its MAC, and nobody else's word counts then.
  const logic = { bench: bench("logic", "RoboticsBrno Logic", ...s3Tags), chip: s3 };
  assert.match(judge("logic-v2.1", logic).why.join(), /read which on the board/);
  assert.ok(ok("logic-v2.1", { ...logic, known: "logic-v2.1" }));
  assert.ok(!ok("logic-v2.0", { ...logic, known: "logic-v2.1" }));
  assert.ok(!ok("logic-v2.1", { ...logic, known: "logic-v2.1", chip: { ...s3, chip: "esp32c3" } }), "a person's word does not change a chip");
});

test("images and partition tables are read as they are on a flash", () => {
  assert.deepEqual(appPartitions(partitions()), [{ offset: 0x10000, size: 0x300000, label: "factory" }]);
  assert.deepEqual(appPartitions(Buffer.alloc(0xc00, 0xff)), []);
  assert.deepEqual(imageIdentity(image("semaphore", "esp32c3")), { project: "semaphore", version: "1", chip: "esp32c3" });
  assert.equal(imageIdentity(Buffer.alloc(0x200, 0xff)), null);
});

test("only a bench build of the type itself is flashed", async () => {
  const build = await mkdtemp(join(tmpdir(), "tet-build-"));
  const make = async (project, chip, power) => {
    await mkdir(join(build, "partition_table"), { recursive: true });
    await writeFile(join(build, "sdkconfig"), `CONFIG_ESP_PHY_MAX_WIFI_TX_POWER=${power}\n`);
    await writeFile(join(build, "app.bin"), image(project, chip));
    await writeFile(join(build, "flasher_args.json"), JSON.stringify({ flash_settings: { flash_mode: "dio", flash_freq: "80m", flash_size: "4MB" },
      flash_files: { "0x8000": "partition_table/partition-table.bin", "0x10000": "app.bin" }, app: { offset: "0x10000", file: "app.bin" } }));
  };
  try {
    await make("robodeck", "esp32s3", 10);
    assert.equal((await benchBuild(build, "robodeck")).at(-1), join(build, "app.bin"));
    await assert.rejects(benchBuild(build, "logic-v2.1"), /the image is of robodeck/);
    await make("robodeck", "esp32s3", 20);
    await assert.rejects(benchBuild(build, "robodeck"), /not for the bench/);
    await make("robodeck", "esp32c3", 10);
    await assert.rejects(benchBuild(build, "robodeck"), /is for esp32c3/);
  } finally {
    await rm(build, { recursive: true, force: true });
  }
});
