import { spawn } from "node:child_process";
import { mkdirSync, rmSync, symlinkSync, writeFileSync } from "node:fs";
import { createServer, connect } from "node:net";
import { join, resolve } from "node:path";
import { createInterface } from "node:readline";
import { pathToFileURL } from "node:url";
import { imageIdentity } from "../identify.mjs";

/**
 * A bench of simulated boards for the dry run: boards.cpp in real time, each board's console a pseudo-terminal (ptys.py), and the state that the simulated
 * `benchd` (benchd.mjs) and `esptool` (esptool.mjs) ask for over a socket. As on the bench: a C3 resets when its port is opened, a
 * board can have another program on it, what nobody reads is lost.
 */
const u32 = (n) => Buffer.from(Uint32Array.of(n).buffer);

/** The start of an ESP-IDF image: the chip it is for and the project it is of. */
export function image(project, chip) {
  const out = Buffer.alloc(0x200);
  out[0] = 0xe9;
  out[12] = { esp32: 0, esp32c3: 5, esp32s3: 9 }[chip];
  u32(0xabcd5432).copy(out, 0x20);
  out.write("1", 0x30);
  out.write(project, 0x50);
  return out;
}

/** A partition table with one app at 0x10000. */
export function partitions() {
  const out = Buffer.alloc(0xc00, 0xff);
  out.writeUInt16LE(0x50aa, 0);
  out[2] = 0;
  out[3] = 0;
  u32(0x10000).copy(out, 4);
  u32(0x300000).copy(out, 8);
  out.fill(0, 12, 32);
  out.write("factory", 12);
  return out;
}

const features = { esp32: "Wi-Fi, BT, Dual Core + LP Core, 240MHz", esp32c3: "Wi-Fi, BT 5 (LE), Single Core, 160MHz", esp32s3: "Wi-Fi, BT 5 (LE), Dual Core + LP Core, 240MHz" };
const names = { esp32: "ESP32-D0WD-V3", esp32c3: "ESP32-C3", esp32s3: "ESP32-S3" };

/**
 * Starts the table in `folder`. `benches`: `{ name, tags, text, notes, mac, chip, flash, psram, project }`, `project` what is on it. Gives
 * the environment that makes bench.mjs use it, and `stop`.
 */
export async function table(folder, benches) {
  const { default: factory } = await import(pathToFileURL(resolve(process.env.TET_BOARDS_SIMULATED ?? "build/boards/tet_boards.mjs")));
  const engine = await factory({ printErr: console.error });
  const call = (name, returns, types, ...args) => engine.ccall(name, returns, types, args);
  const boards = benches.filter((bench) => bench.mac).map((bench, i) => ({ ...bench, i, leased: 0, regions: new Map() }));
  for (const board of boards) {
    call("boards_add", "number", ["string"], board.mac);
    if (board.project) {
      board.regions.set(0x8000, partitions());
      board.regions.set(0x10000, image(board.project, board.chip));
      if (board.tet) call("boards_flash", null, ["number", "string", "number"], board.i, board.project, 1);
    }
  }

  const ptys = spawn(process.env.TET_BOARDS_PYTHON ?? "python3", [join(import.meta.dirname, "ptys.py"), String(boards.length)], { stdio: ["pipe", "pipe", "inherit"] });
  const started = new Promise((done) => createInterface({ input: ptys.stdout }).on("line", (text) => {
    const it = JSON.parse(text);
    if (it.pty) { it.pty.forEach((path, i) => (boards[i].pty = path)); done(); }
    else if (it.line) call("boards_say", null, ["number", "string"], it.i, it.line);
    else if (it.open && boards[it.i].chip === "esp32c3") call("boards_power", null, ["number", "number"], it.i, 2);
  }));
  await started;

  let then = performance.now(), lease = 0, left = 0;
  const pass = setInterval(() => {
    const now = performance.now();
    // As fast as the boards' time is, and no more at once than half a second, should the computer have been busy.
    const ms = Math.min(500, Math.floor(now - then + left));
    left = Math.min(0, now - then + left - ms) || 0;
    then = now;
    for (const line of call("boards_run", "string", ["number"], Math.max(ms, 1)).split("\n")) {
      const space = line.indexOf(" ");
      if (space > 0) ptys.stdin.write(JSON.stringify({ i: Number(line.slice(0, space)), text: line.slice(space + 1) + "\r\n" }) + "\n");
    }
  }, 40);

  // The boards also as plugged into a computer, for a run without benchd: what /sys and /dev would have of them. One that is flashed gets another number.
  const sys = join(folder, "sys"), dev = join(folder, "dev");
  let number = 0;
  const plug = (board) => {
    const usb = join(sys, "devices", `9-${board.i + 1}`), colons = board.mac.match(/../g).join(":").toUpperCase(), native = board.chip === "esp32c3";
    if (board.port) for (const gone of [join(sys, "class/tty", board.port), join(dev, board.port)]) rmSync(gone, { recursive: true });
    board.port = `tty${native ? "ACM" : "USB"}${number++}`;
    for (const made of [join(usb, "1.0"), join(sys, "class/tty", board.port), dev]) mkdirSync(made, { recursive: true });
    const known = native ? { idVendor: "303a", idProduct: "1001", product: "USB JTAG/serial debug unit", serial: colons } : { idVendor: "1a86", idProduct: "7523", product: "USB Serial" };
    for (const [name, value] of Object.entries(known)) writeFileSync(join(usb, name), value + "\n");
    symlinkSync(join(usb, "1.0"), join(sys, "class/tty", board.port, "device"));
    symlinkSync(board.pty, join(dev, board.port));
    board.keys = [`usb:serial=${colons}`, `usb:socket=9-${board.i + 1}`];
  };
  for (const board of boards) plug(board);

  const at = (path) => boards.find((board) => board.path === path || board.pty === path || board.keys.includes(path) || join(dev, board.port) === path);
  const read = (board, offset, size) => {
    const out = Buffer.alloc(size, 0xff);
    for (const [start, bytes] of board.regions) {
      const from = Math.max(offset, start), to = Math.min(offset + size, start + bytes.length);
      if (from < to) bytes.copy(out, from - offset, from - start, to - start);
    }
    return out;
  };
  const does = {
    benches: () => benches.map((bench) => {
      const held = boards.find((board) => board.name === bench.name)?.leased;
      return `${bench.name.padEnd(14)} ${held ? `held by a test (lease ${held})` : "free"}\n               ${bench.tags.join(" ")}\n               ${bench.text}`;
    }).join("\n"),
    claim: ({ slots }) => {
      const id = lease + 1, got = {};
      for (const [slot, tags] of Object.entries(slots)) {
        const board = boards.find((one) => !one.leased && !Object.values(got).includes(one) && tags.every((tag) => one.tags.includes(tag)));
        if (!board) throw Error(`no free bench for ${slot}: ${tags.join(" ")}`);
        got[slot] = board;
      }
      lease = id;
      const lines = [`lease ${id} — expires at 1 (unix seconds)`], notes = [];
      for (const [slot, board] of Object.entries(got)) {
        board.leased = id;
        const place = join(folder, "leases", `l${id}`, slot);
        mkdirSync(place, { recursive: true });
        board.path = join(place, "console");
        symlinkSync(board.pty, board.path);
        lines.push(`  LAB_${slot.toUpperCase()}_CONSOLE = ${board.path}`);
        if (board.notes) notes.push("", `--- notes for slot ${slot} ---`, board.notes);
      }
      return [...lines, ...notes, "", "If a device later gives ENOENT or EIO, your lease ended — claim again."].join("\n");
    },
    release: ({ lease: id }) => {
      for (const board of boards) if (board.leased === id) { rmSync(board.path); board.leased = 0; board.path = null; }
      return `released lease ${id}`;
    },
    renew: ({ lease: id }) => `lease ${id} now expires at 2`,
    wait_ready: ({ lease: id }) => `lease ${id} is ready`,
    chip: ({ port }) => {
      const board = at(port);
      return [`Connected to ${names[board.chip]} on ${port}:`, `Chip type:          ${names[board.chip]} (revision v0.4)`,
        `Features:           ${features[board.chip]}${board.psram ? `, Embedded PSRAM ${board.psram}MB (AP_3v3)` : ""}`, "Crystal frequency:  40MHz",
        `MAC:                ${board.mac.match(/../g).join(":")}`, "", "Manufacturer: 20", `Detected flash size: ${board.flash}MB`].join("\n");
    },
    read: ({ port, offset, size }) => read(at(port), offset, size).toString("base64"),
    erase: ({ port }) => { const board = at(port); board.regions.clear(); call("boards_flash", null, ["number", "string", "number"], board.i, "", 1); return ""; },
    write: ({ port, files }) => {
      const board = at(port);
      for (const [offset, data] of files) board.regions.set(offset, Buffer.from(data, "base64"));
      call("boards_flash", null, ["number", "string", "number"], board.i, imageIdentity(board.regions.get(0x10000))?.project ?? "", 0);
      plug(board);
      return "";
    },
    reset: ({ port }) => { call("boards_power", null, ["number", "number"], at(port).i, 1); return ""; },
    lit: ({ port }) => call("boards_lit", "string", ["number"], at(port).i),
  };

  const socket = join(folder, "table.sock");
  const server = createServer((client) => createInterface({ input: client }).on("line", (line) => {
    const { does: what, ...args } = JSON.parse(line);
    try { client.end(JSON.stringify({ result: does[what](args) }) + "\n"); } catch (error) { client.end(JSON.stringify({ error: error.message }) + "\n"); }
  }).on("error", () => {}));
  await new Promise((done) => server.listen(socket, done));
  return {
    env: {
      TET_BOARDS_TABLE: socket, TET_BOARDS_LEASES: join(folder, "leases") + "/", TET_BOARDS_KEPT: join(folder, "kept"),
      TET_BOARDS_BENCHD: join(import.meta.dirname, "benchd.mjs"), TET_BOARDS_ESPTOOL: join(import.meta.dirname, "esptool.mjs"),
      TET_BOARDS_SYS: sys, TET_BOARDS_DEV: dev,
    },
    stop() { clearInterval(pass); server.close(); ptys.kill(); },
  };
}

/** Asks the table of $TET_BOARDS_TABLE. */
export function ask(what, args = {}) {
  return new Promise((done, failed) => {
    const socket = connect(process.env.TET_BOARDS_TABLE);
    socket.on("error", failed);
    createInterface({ input: socket }).on("line", (line) => { const { result, error } = JSON.parse(line); if (error) failed(Error(error)); else done(result); });
    socket.write(JSON.stringify({ does: what, ...args }) + "\n");
  });
}
