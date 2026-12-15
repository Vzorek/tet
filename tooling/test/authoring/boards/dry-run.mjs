/**
 * The run on boards without a board: the same parts, against a simulated bench (simulated/table.mjs) with one board of each type, a bare ESP32-S3 that
 * has somebody else's program on it, and a board that is not Tet's.
 *
 *     TET_BOARDS_SIMULATED=<tet_boards.mjs> TET_BOARDS_PYTHON=<python with pyserial> node dry-run.mjs [part]...
 *
 * The parts may also come in $TET_BOARDS_PARTS. With TET_BOARDS_PLUGGED=1 the boards are plugged in here, as a map says, and there is no benchd.
 */
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { mkdir, mkdtemp, readdir, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { types } from "./identify.mjs";
import { image, partitions, table } from "./simulated/table.mjs";

const folder = await mkdtemp(join(tmpdir(), "tet-boards-"));
const c3 = (i, more) => ({ name: `c3-${i}`, tags: ["arch=riscv", "console=usbjtag", "soc=esp32c3"], text: `ESP32-C3 board ${i} on a bench`, mac: `0200000000a${i}`, chip: "esp32c3", flash: 4, ...more });
const s3 = (name, i, text, more) => ({ name, tags: ["arch=xtensa", "console=uart", `board=${name}`, "soc=esp32s3"], text, mac: `0200000000b${i}`, chip: "esp32s3", flash: 16, psram: 8, ...more });
const bench = [
  c3(1, { project: "semaphore", tet: true }), c3(2), c3(3, { project: "blink" }),
  s3("devkit", 1, "ESP32-S3-DevKitC-1 N16R8, 16 MiB flash and 8 MiB octal PSRAM, UART console", { project: "somebodys-program" }),
  s3("logic", 2, "RoboticsBrno Logic v2.1, ESP32-S3"),
  s3("robodeck", 3, "RoboticsBrno RoboDeck, its ESP32-S3 Saturn N16R8"),
  { name: "box", tags: ["arch=xtensa", "console=uart", "soc=esp32"], text: "The RG box of the routing system, ESP32", mac: "0200000000c1", chip: "esp32", flash: 4 },
  { name: "other", tags: ["console=uart", "soc=mcxn947"], text: "A board that is not ours" },
];

/** A bench build of each type, as the build leaves one, of images that only say what they are. */
async function firmware(at) {
  for (const [type, { chip, flash }] of Object.entries(types)) {
    const build = join(at, type);
    await mkdir(join(build, "partition_table"), { recursive: true });
    await writeFile(join(build, "sdkconfig"), "CONFIG_ESP_PHY_MAX_WIFI_TX_POWER=10\n");
    await writeFile(join(build, `${type}.bin`), image(type, chip));
    await writeFile(join(build, "partition_table/partition-table.bin"), partitions());
    await writeFile(join(build, "flasher_args.json"), JSON.stringify({
      flash_settings: { flash_mode: "dio", flash_freq: "80m", flash_size: `${flash}MB` },
      flash_files: { "0x8000": "partition_table/partition-table.bin", "0x10000": `${type}.bin` }, app: { offset: "0x10000", file: `${type}.bin` },
    }));
  }
}

const there = await table(folder, bench);
try {
  await firmware(join(folder, "firmware"));
  if (process.env.TET_BOARDS_PLUGGED) {
    const boards = {}, colons = (mac) => mac.match(/../g).join(":").toUpperCase(), ours = bench.filter((one) => one.mac);
    for (const [i, { chip, name, mac }] of ours.entries())
      (boards[chip === "esp32c3" ? "semaphore" : { devkit: "s3-root", logic: "logic-v2.1", box: "rg_box" }[name] ?? name] ??= []).push(chip === "esp32c3" ? colons(mac) : { socket: `9-${i + 1}`, mac });
    await writeFile(join(folder, "map.json"), JSON.stringify({ boards }, null, 1));
    Object.assign(there.env, { TET_BOARDS_MAP: join(folder, "map.json"), TET_BOARDS_BENCHD: "none" });
  }
  const child = spawn(process.execPath, [join(import.meta.dirname, "run.mjs"), ...process.argv.slice(2)],
    { stdio: "inherit", env: { ...process.env, ...there.env, TET_BOARDS_FIRMWARE: join(folder, "firmware") } });
  for (const signal of ["SIGINT", "SIGTERM"]) process.once(signal, () => child.kill(signal));
  process.exitCode = await new Promise((done) => child.on("exit", (code) => done(code ?? 1)));
  assert.deepEqual(await readdir(join(folder, "leases")).then(async (leases) => (await Promise.all(leases.map((lease) => readdir(join(folder, "leases", lease), { recursive: true })))).flat().filter((name) => name.endsWith("console")), () => []),
    [], "every board was given back");
} finally {
  there.stop();
  await rm(folder, { recursive: true, force: true });
}
