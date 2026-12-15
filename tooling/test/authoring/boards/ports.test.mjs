import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { mkdirSync, mkdtempSync, rmSync, symlinkSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { after, test } from "node:test";
import { judge } from "./identify.mjs";
import { findPort, keyOf, openers, parseMap, pathOf, ports } from "./ports.mjs";

// As a computer had it: two boards on their own USB, two CH340 bridges that share one name, a CP2102 with the serial of every CP2102.
const folder = mkdtempSync(join(tmpdir(), "tet-ports-"));
after(() => rmSync(folder, { recursive: true }));
process.env.TET_BOARDS_SYS = join(folder, "sys");
process.env.TET_BOARDS_DEV = join(folder, "dev");
const espressif = { idVendor: "303a", idProduct: "1001", product: "USB JTAG/serial debug unit" }, ch340 = { idVendor: "1a86", idProduct: "7523", product: "USB Serial" };
mkdirSync(join(folder, "dev/serial/by-id"), { recursive: true });
mkdirSync(join(folder, "sys/class/tty/tty0"), { recursive: true });
function plug(name, socket, says, id) {
  const usb = join(folder, "sys/devices", socket);
  mkdirSync(join(usb, "1.0"), { recursive: true });
  for (const [file, value] of Object.entries(says)) writeFileSync(join(usb, file), value + "\n");
  mkdirSync(join(folder, "sys/class/tty", name));
  symlinkSync(join(usb, "1.0"), join(folder, "sys/class/tty", name, "device"));
  writeFileSync(join(folder, "dev", name), "");
  if (id) symlinkSync(`../../${name}`, join(folder, "dev/serial/by-id", id));
}
plug("ttyACM0", "9-2", { ...espressif, serial: "02:00:00:00:00:A1" }, "usb-Espressif_USB_JTAG_serial_debug_unit_02:00:00:00:00:A1-if00");
plug("ttyACM3", "9-5", { ...espressif, serial: "02:00:00:00:00:A2" });
plug("ttyUSB0", "9-8", ch340, "usb-1a86_USB_Serial-if00-port0");
plug("ttyUSB1", "9-9", ch340);
plug("ttyUSB2", "9-7", { idVendor: "10c4", idProduct: "ea60", product: "CP2102 USB to UART Bridge Controller", serial: "0001" }, "usb-Silicon_Labs_CP2102_USB_to_UART_Bridge_Controller_0001-if00-port0");
const there = await ports();
const why = (board, type, never) => findPort(there, board, type, never).why, name = (board, type) => findPort(there, board, type).port?.name;

test("the ports are read without opening one, also those that /dev/serial/by-id lacks", () => {
  assert.deepEqual(there.map((port) => [port.name, port.socket, port.native]).sort(), [["ttyACM0", "9-2", true], ["ttyACM3", "9-5", true], ["ttyUSB0", "9-8", false], ["ttyUSB1", "9-9", false], ["ttyUSB2", "9-7", false]]);
});

test("a board is found by its serial, its name or its socket, and by nothing else", () => {
  assert.equal(name({ serial: "02:00:00:00:00:a2" }, "semaphore"), "ttyACM3");
  assert.equal(name({ id: "usb-Silicon_Labs_CP2102_USB_to_UART_Bridge_Controller_0001-if00-port0" }, "rg_box"), "ttyUSB2");
  assert.equal(name({ socket: "9-9" }, "s3-root"), "ttyUSB1");
  assert.match(why({ serial: "02:00:00:00:00:A9" }, "semaphore"), /not plugged in/);
  assert.match(why({ id: "usb-1a86_USB_Serial-if00-port0" }, "s3-root"), /2 ports have the name .*: give the socket, one of 9-8, 9-9/);
});

test("a board at the wrong one of its connectors is refused", () => {
  assert.match(why({ serial: "02:00:00:00:00:A1" }, "robodeck"), /its UART: plug in its other connector/);
  assert.match(why({ socket: "9-8" }, "semaphore"), /the chip's own USB$/);
});

test("a board that is off limits is refused, however it is named", () => {
  assert.match(why({ socket: "9-2" }, "semaphore", ["0200000000a1"]), /under "never"/);
  assert.throws(() => parseMap('{"boards": {"semaphore": "02:00:00:00:00:A1"}, "never": ["02:00:00:00:00:a1"]}'), /under "never"/);
  assert.throws(() => parseMap('{"boards": {"rg_box": {"socket": "9-7", "mac": "0200000000a1"}}, "never": ["02:00:00:00:00:A1"]}'), /under "never"/);
});

test("a map that says too little, or anything twice, is refused", () => {
  assert.deepEqual(parseMap('{"boards": {"semaphore": ["02:00:00:00:00:A1"], "rg_box": {"socket": "9-7", "mac": "02:00:00:00:00:C1"}}}').boards,
    { semaphore: [{ serial: "02:00:00:00:00:A1", id: undefined, socket: undefined, mac: "0200000000a1" }], rg_box: [{ serial: undefined, id: undefined, socket: "9-7", mac: "0200000000c1" }] });
  for (const [given, says] of [
    ['{"boards": {"logic": "02:00:00:00:00:A1"}}', /logic is none of/],
    ['{"boards": {"semaphore": ["02:00:00:00:00:A1", "02:00:00:00:00:a1"]}}', /there twice/],
    ['{"boards": {"rg_box": {"id": "/dev/ttyUSB0"}}}', /number changes/],
    ['{"boards": {"rg_box": {"socket": "ttyUSB0"}}}', /number changes/],
    ['{"boards": {"rg_box": "0001"}}', /no MAC/],
    ['{"boards": {"rg_box": {"mac": "02:00:00:00:00:C1"}}}', /give one of/],
    ['{"semaphore": []}', /it has "boards" and "never"/],
  ]) assert.throws(() => parseMap(given), says, given);
});

test("a board keeps its key while its number changes", async () => {
  const key = keyOf(there.find((port) => port.name === "ttyACM3"));
  assert.equal(await pathOf(key), join(folder, "dev/ttyACM3"));
  rmSync(join(folder, "sys/class/tty/ttyACM3"), { recursive: true });
  assert.equal(await pathOf(key), null);
  plug("ttyACM7", "9-5", {});
  assert.equal(await pathOf(key), join(folder, "dev/ttyACM7"));
});

test("a port that a program has open is seen", async () => {
  const path = join(folder, "dev/ttyUSB1");
  assert.deepEqual(await openers(path), []);
  const child = spawn("sh", ["-c", `exec 3< "${path}"; echo; read wait`], { stdio: ["pipe", "pipe", "inherit"] });
  await new Promise((done) => child.stdout.once("data", done));
  const by = await openers(path);
  child.kill();
  assert.equal(by.length, 1);
  assert.match(by[0], new RegExp(`\\(${child.pid}\\)`));
});

test("a board of the map must have the chip and the MAC that the map says", () => {
  const bench = { tags: ["soc=esp32s3"], text: "" }, chip = { chip: "esp32s3", flash: 16, psram: 8, mac: "0200000000b1" }, mapped = { mac: "0200000000b1" };
  const verdict = (more, type = "s3-root") => judge(type, { bench, chip, mapped, projects: ["somebodys-program"], ...more });
  assert.deepEqual(verdict({}), { ok: true, save: true, why: [] });
  assert.match(verdict({ mapped: { mac: "0200000000b2" } }).why.join(), /its MAC is 0200000000b1, the map says 0200000000b2/);
  assert.match(verdict({ mapped: {} }).why.join(), /if it is the s3-root, put that into the map/);
  assert.match(verdict({ chip: { ...chip, chip: "esp32c3" } }).why.join(), /its chip is esp32c3/);
  assert.match(verdict({ chip: { ...chip, psram: 0 } }).why.join(), /PSRAM/);
  assert.match(verdict({ projects: ["robodeck"] }).why.join(), /it runs the firmware of a robodeck/);
  assert.match(verdict({ known: "robodeck" }).why.join(), /a person said that this board is a robodeck/);
});
