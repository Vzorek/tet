import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { mkdir, readFile, writeFile } from "node:fs/promises";
import { homedir } from "node:os";
import { join } from "node:path";
import { createInterface } from "node:readline";
import { until } from "../journey.mjs";
import { benchRadio, consoleOf, Flash, python, run } from "./esptool.mjs";
import { claimTags, judge, parseBenches, types } from "./identify.mjs";
import { findPort, keyOf, openers, parseMap, pathOf, ports } from "./ports.mjs";

const benchd = () => (process.env.TET_BOARDS_BENCHD ? [process.execPath, process.env.TET_BOARDS_BENCHD] : ["benchd"]);
/** What outlives a run and is nobody else's: the types a person confirmed, by MAC, and the flashes kept before the first erase. */
export const kept = process.env.TET_BOARDS_KEPT ?? join(process.env.XDG_STATE_HOME ?? join(homedir(), ".local/state"), "tet-boards");

/** How long a claim lasts without this program, and how often it is renewed while it works. */
const ttl = 600, renewEvery = 180;

export const benches = async () => {
  const [program, ...args] = benchd();
  return parseBenches(await run(program, [...args, "benches"], { ms: 20_000 }));
};

export async function known() {
  try {
    return JSON.parse(await readFile(join(kept, "boards.json"), "utf8"));
  } catch (error) {
    if (error.code === "ENOENT") return {};
    throw error;
  }
}

/** Between the starts of two boards at one hub, whose radios would take their power at once. */
const pause = () => new Promise((next) => setTimeout(next, process.env.TET_BOARDS_TABLE ? 100 : 3000));

/** The boards that are plugged in here, if a map says which are which. */
export const map = async () => (process.env.TET_BOARDS_MAP ? parseMap(await readFile(process.env.TET_BOARDS_MAP, "utf8")) : null);

/** A person read on the board what it is. */
export async function confirm(mac, type) {
  assert.match(mac, /^[0-9a-f]{12}$/, "a MAC is 12 hexadecimal digits");
  assert.ok(type in types, `a type is one of ${Object.keys(types).join(", ")}`);
  await mkdir(kept, { recursive: true });
  await writeFile(join(kept, "boards.json"), JSON.stringify({ ...(await known()), [mac]: type }, null, 2) + "\n");
}

/** benchd's MCP server, whose session holds the claims: they end with this program, and it alone can renew them. */
class Broker {
  #last = 0;
  #waiting = new Map();

  constructor() {
    const [program, ...args] = benchd();
    this.child = spawn(program, [...args, "mcp"], { stdio: ["pipe", "pipe", "ignore"] });
    this.child.on("exit", () => { for (const { failed } of this.#waiting.values()) failed(Error("benchd ended")); });
    createInterface({ input: this.child.stdout }).on("line", (line) => {
      if (!line.trim()) return;
      const { id, result, error } = JSON.parse(line), asked = this.#waiting.get(id);
      this.#waiting.delete(id);
      if (error) asked?.failed(Error(error.message));
      else asked?.done(result);
    });
    this.ready = this.#ask("initialize", { protocolVersion: "2025-03-26", capabilities: {}, clientInfo: { name: "tet-boards", version: "1" } })
      .then(() => this.child.stdin.write(JSON.stringify({ jsonrpc: "2.0", method: "notifications/initialized" }) + "\n"));
  }

  #ask(method, params) {
    const id = ++this.#last;
    return new Promise((done, failed) => {
      this.#waiting.set(id, { done, failed });
      this.child.stdin.write(JSON.stringify({ jsonrpc: "2.0", id, method, params }) + "\n");
    });
  }

  async tool(name, args = {}) {
    await this.ready;
    const { content, isError } = await this.#ask("tools/call", { name, arguments: args }), text = content.map((part) => part.text ?? "").join("\n");
    if (isError) throw Error(text);
    return text;
  }
}

/** What `claim` answers: the lease, each slot's console and notes. */
export function parseClaim(text) {
  const slots = {};
  for (const [, slot, path] of text.matchAll(/^\s*LAB_(\w+)_CONSOLE\s*=\s*(\S+)/gm)) slots[slot.toLowerCase()] = { path, notes: "" };
  for (const [, slot, notes] of text.matchAll(/^--- notes for (?:slot )?(\w+) ---\n([\s\S]*?)(?=^--- notes for |$(?![\s\S]))/gm)) if (slots[slot.toLowerCase()]) slots[slot.toLowerCase()].notes = notes.trim();
  return { lease: Number(/\blease (\d+)/.exec(text)?.[1]), slots };
}

/** Fields of a `TET STATUS` line. */
export function fields(line) {
  return Object.fromEntries([...line.matchAll(/(\w+)=("[^"]*"|\S*)/g)].map(([, key, value]) => [key, value.replace(/^"|"$/g, "")]));
}

/** One board, its console held by console.py for the whole run. */
export class Board {
  lines = [];
  faults = [];
  #waiting = new Map();
  #last = 0;

  constructor(slot, type, path, notes, log) {
    Object.assign(this, { slot, type, path, notes, log, mac: null, pty: null, name: `${type} ${slot}` });
  }

  async open() {
    this.child = spawn(python, [join(import.meta.dirname, "console.py"), this.path, this.log], { stdio: ["pipe", "pipe", "inherit"] });
    createInterface({ input: this.child.stdout }).on("line", (text) => this.#heard(JSON.parse(text)));
    this.child.on("exit", () => { this.ended = true; });
    await until(() => { assert.ok(!this.ended, `${this.name}: its console did not open`); return this.pty; }, `the console of ${this.name}`, 60_000);
  }

  #heard(it) {
    if (it.pty) this.pty = it.pty;
    if (it.id) {
      const asked = this.#waiting.get(it.id);
      this.#waiting.delete(it.id);
      if (it.error) asked.failed(Error(`${this.name}: ${it.error}`));
      else asked.done();
    }
    if (it.data) this.onData?.(it);
    if (it.lost) this.onData?.(it);
    if (!it.line) return;
    // What the board printed as it booted may end in the middle of a line, before an answer.
    const line = it.line.includes("TET ") ? it.line.slice(it.line.indexOf("TET ")) : it.line;
    this.lines.push(line);
    const ready = /^TET READY ([0-9a-f]{12}) .*?radio=(-?\d+)/.exec(line);
    if (ready) {
      this.mac = ready[1];
      if (Number(ready[2]) > benchRadio) this.faults.push(`at ${ready[2]} dBm, over the bench's ${benchRadio}: ${line}`);
      // It forgets whom to hear as it restarts.
      if (this.hears) this.send({ say: `hear ${this.hears.join(" ")}` }).catch(() => {});
    }
    if (/^TET FAIL|Guru Meditation|abort\(\)|assert failed|task_wdt|Brownout|^TET ERROR [A-Z]\w*$/.test(line)) this.faults.push(line);
  }

  send(what) {
    const id = ++this.#last;
    return new Promise((done, failed) => {
      this.#waiting.set(id, { done, failed });
      this.child.stdin.write(JSON.stringify({ ...what, id }) + "\n");
    });
  }

  /** Types `line` and waits for the line `wanted` finds, which came after it. Asked again once, as a line can be lost while the port comes back. */
  async ask(line, wanted = new RegExp(`^TET (OK|ERROR) ${line.split(" ")[0]}\\b`), ms = 8000) {
    for (let turn = 0; ; ++turn) {
      const from = this.lines.length;
      await this.send({ say: line });
      try {
        return await until(() => this.lines.slice(from).find((text) => wanted.test(text)), `${this.name} to answer ${line}`, ms);
      } catch (error) {
        if (turn || line.startsWith("in ")) throw error;
      }
    }
  }

  /** A command that must be done: what it answers. */
  async command(line, ms) {
    const answer = await this.ask(line, undefined, ms);
    assert.match(answer, /^TET OK /, `${this.name}: ${line}`);
    return answer.split(" ").slice(3).join(" ");
  }

  async status() { return fields(await this.ask("status", /^TET STATUS /)); }
  async state() { return fields(await this.ask("state", /^TET STATE\b/)); }

  /** An event of its hardware, as its console makes it: whether the game took it. */
  async press(event) { return (await this.command(`in ${event}`)) === "1"; }

  async waitFor(wanted, from = 0, ms = 30_000) {
    return until(() => this.lines.slice(from).find((line) => wanted.test(line)), `${this.name} to print ${wanted}`, ms);
  }

  /** Resets it as its button does, without a word to its firmware. */
  async reset() {
    const from = this.lines.length;
    // A pseudo-terminal has no reset line: the simulated table resets its board.
    if (process.env.TET_BOARDS_TABLE) await (await import("./simulated/table.mjs")).ask("reset", { port: this.path });
    else await this.send({ reset: 1 });
    await this.waitFor(/^TET READY /, from, 60_000);
  }

  async restart(line = "restart") {
    const from = this.lines.length;
    await this.send({ say: line });
    await this.waitFor(/^TET READY /, from, line === "wipe" ? 240_000 : 60_000);
  }

  close() { this.child?.stdin.end(); }
}

/** The events that make a cut in the game of the run (game/), by type. */
export const cut = { semaphore: "tap", "s3-root": "tap", rg_box: "primary", "logic-v2.0": "right_enter_clicked", "logic-v2.1": "right_enter_clicked", robodeck: "up_clicked" };

/**
 * The boards of one part of the run. `claim` looks at the benches anew, asks for what is there, and checks each board before it is used:
 * a board that is not what was asked for is given back untouched.
 */
export class Bench {
  boards = [];
  skipped = [];
  #broker = null;
  #leases = new Set();
  #tried = new Set();

  /** `folder`: where the consoles are kept; `firmware`: a folder with a bench build for each type; `skip`: how many boards of each type of the map are not for it. */
  constructor(folder, firmware, reason, skip = 0) {
    Object.assign(this, { folder, firmware, reason, skip });
    this.timer = setInterval(() => this.#renew(), renewEvery * 1000);
    this.timer.unref();
  }

  async #renew() {
    for (const lease of this.#leases)
      await this.#broker.tool("renew", { lease, extra_seconds: ttl }).catch((error) => console.error(`lease ${lease} was not renewed: ${error.message}`));
  }

  /**
   * Claims one board of each type in `wanted` (a type twice for two), each in a claim of its own, so that one that is gone
   * leaves the others. Those in `optional` are only said to be missing; without one of `wanted` the part is skipped.
   */
  async claim(wanted, optional = []) {
    await mkdir(this.folder, { recursive: true });
    for (const [at, type] of [...wanted, ...optional].entries()) {
      const got = await this.#claimOne(type, String.fromCharCode(97 + this.boards.length));
      if (got.board) this.boards.push(got.board);
      else {
        this.skipped.push({ type, why: got.why });
        console.log(`no ${type}: ${got.why}`);
        if (at < wanted.length) throw new Missing(`needs a ${type}: ${got.why}`);
      }
    }
    return this.boards;
  }

  async #claimOne(type, slot) {
    const here = await this.#plugged(type, slot);
    if (here.board) return here;
    if (here.only) return { why: here.why };
    const there = await benches().catch((error) => { if (here.why) return []; throw error; }), { tags, why } = claimTags(there, type);
    if (!tags) return { why: [here.why, why].filter(Boolean).join("; ") };
    this.#broker ??= new Broker();
    let text;
    try {
      text = await this.#broker.tool("claim", { slots: { [slot]: tags }, ttl_seconds: ttl, reason: this.reason });
    } catch (error) {
      return { why: error.message };
    }
    const { lease, slots } = parseClaim(text);
    assert.ok(Number.isInteger(lease), `benchd answered: ${text}`);
    this.#leases.add(lease);
    const give = async (reason) => { await this.#giveBack(lease); return { why: reason }; };
    if (!slots[slot]) return give(`the claim gave no console: ${text}`);

    // The benches as they were before it: what those that fit these tags say together, as the claim does not say which it gave.
    const fits = there.filter((bench) => tags.every((tag) => bench.tags.includes(tag)));
    const bench = { tags: fits[0].tags, text: [...new Set(fits.map((one) => one.text))].join(" ") };
    const usb = fits.every((one) => one.tags.includes("console=usbjtag"));
    const board = new Board(slot, type, slots[slot].path, slots[slot].notes, join(this.folder, `${slot}-${type}.txt`));
    Object.assign(board, { lease, bench, flash: new Flash(board.path, types[type].chip, usb, (line) => console.log(`  ${board.name}: ${line}`)) });
    const verdict = await this.#identify(board);
    if (!verdict.ok) return give(`not used, and nothing on it was changed: ${verdict.why.join("; ")}${verdict.mac
      ? `. If a person reads on the board that it is a ${type}: node run.mjs confirm ${verdict.mac} ${type}` : ""}`);
    return { board };
  }

  /** A board of the map (ports.mjs), the first of its type that is there and not taken yet: `{ board }`, or `{ why }`; `only`, that no bench is asked. */
  async #plugged(type, slot) {
    const said = await map();
    if (!said) return {};
    const why = [];
    for (const one of (said.boards[type] ?? []).slice(this.skip)) {
      const key = one.serial ?? one.id ?? one.socket;
      if (this.#tried.has(key)) continue;
      this.#tried.add(key);
      const { port, why: no } = findPort(await ports(), one, type, said.never, await consoleOf(join(this.firmware, type)));
      if (!port) { why.push(no); continue; }
      const board = new Board(slot, type, keyOf(port), "", join(this.folder, `${slot}-${type}.txt`));
      const bench = { tags: [`soc=${types[type].chip}`], text: `the map's ${type}, ${port.serial || `at socket ${port.socket}`}` };
      // Looked up, and looked at for other programs, each time: its number may have changed, and somebody may have opened it.
      const path = () => this.#unused(board);
      assert.ok(!this.boards.some((other) => other.path === board.path), `the map gives the board ${board.path} twice`);
      Object.assign(board, { bench, mapped: { mac: one.mac }, flash: new Flash(path, types[type].chip, port.native, (line) => console.log(`  ${board.name}: ${line}`)) });
      const verdict = await this.#identify(board);
      if (verdict.ok) return { board };
      why.push(`${bench.text}: not used, and nothing on it was changed: ${verdict.why.join("; ")}`);
    }
    // A board that was refused is a fault of the map, not a reason to take another from a bench.
    return { why: why.join("; ") || `the map has no ${said.boards[type] ? "further " : ""}${type}`, only: why.length > 0 || process.env.TET_BOARDS_BENCHD === "none" };
  }

  /**
   * Silences the boards of the map that this part does not use, until they restart. A board left on keeps the game it last heard,
   * and a device follows the highest register it hears: one that restarts listens before it is told whom to hear, and would take
   * every board of the part into that game.
   */
  async quieten() {
    const said = await map();
    for (const [type, listed] of Object.entries(said?.boards ?? {})) for (const one of listed) {
      const { port } = findPort(await ports(), one, type, said.never, await consoleOf(join(this.firmware, type)));
      if (!port || this.boards.some((board) => board.path === keyOf(port))) continue;
      const name = `${type} ${one.mac ?? one.serial}`, other = new Board("other", type, keyOf(port), "", join(this.folder, `other-${type}-${port.socket}.txt`));
      try {
        assert.ok(!(await openers(await pathOf(other.path))).length, "another program has it open");
        await other.open();
        const status = await other.status();
        await other.command("isolate 1");
        console.log(`  ${name}: silent, as this part does not use it${Number(status.session) ? `; it knew game ${status.game}` : ""}`);
      } catch (error) {
        console.log(`  ${name}: not silenced: ${error.message}`);
      }
      other.close();
    }
  }

  /** The path of a board of the map now, once nobody has it open. */
  async #unused(board) {
    const path = await until(() => pathOf(board.path), `${board.name} to be plugged in`, 30_000), by = await openers(path);
    assert.ok(!by.length, `${board.name} at ${path} is open in ${by.join(", ")}: close it there first`);
    return path;
  }

  /** Waits until its console is there after a reset. */
  async #ready(board) {
    if (board.lease) await this.#broker.tool("wait_ready", { lease: board.lease });
    else await this.#unused(board);
  }

  /** Reads what the board is, and judges it. */
  async #identify(board) {
    try {
      board.found = await board.flash.probe();
    } catch (error) {
      if (board.flash.path instanceof Function && error.code === "ERR_ASSERTION") return { ok: false, why: [error.message] };
      return { ok: false, why: [`it could not be read: ${error.message}`] };
    }
    await this.#ready(board);
    const { chip, projects } = board.found;
    let status = null;
    if (projects.some((project) => project in types)) {
      await board.open();
      status = await board.status().catch(() => null);
      board.close();
      await until(() => board.ended, "its console to close");
      Object.assign(board, { pty: null, ended: false });
    }
    const verdict = judge(board.type, { bench: board.bench, notes: board.notes, chip, projects, status, known: (await known())[chip.mac], mapped: board.mapped });
    board.save = verdict.save;
    return { ...verdict, mac: chip.mac };
  }

  /** `flash` on each board, one after another. */
  async flashAll() {
    for (const board of this.boards) {
      await this.flash(board);
      await pause();
    }
  }

  /** Puts the bench firmware on a board that `claim` let through, keeping what was on it if that was not Tet's, and opens its console. */
  async flash(board) {
    if (board.save) board.saved = await board.flash.save(join(kept, "flashes"), board.found.chip);
    await board.flash.write(join(this.firmware, board.type), board.type);
    await this.#ready(board);
    return this.open(board);
  }

  /** Opens its console and checks that it is a bench build, at low power. */
  async open(board) {
    await board.open();
    const status = await board.status();
    board.mac = status.mac;
    assert.equal(status.mac, board.found.chip.mac, `${board.name}: its console gives the MAC of its chip`);
    assert.ok(Number(status.radio) <= benchRadio, `${board.name} is at ${status.radio} dBm, over the bench's ${benchRadio}`);
    assert.deepEqual(board.faults.filter((line) => !/^TET ERROR/.test(line)), [], board.name);
    return status;
  }

  /**
   * Leaves no board a root or in a game, and lets them hear only each other: boards tell each other of the game they know, and another
   * that is on, of an earlier part or of somebody else, would take these into its own. All fall silent first; then one after another
   * forgets and restarts, as a radio that starts takes the most power of all.
   */
  async forget() {
    const boards = this.boards.filter((board) => board.pty && !board.ended), macs = boards.map((board) => board.mac);
    for (const board of boards) {
      board.hears = macs;
      await board.command(`hear ${macs.join(" ")}`);
    }
    for (let left = 3; ; --left) {
      const states = await Promise.all(boards.map((board) => board.status()));
      if (!states.some((status) => status.root === "1" || Number(status.session))) break;
      assert.ok(left, "a game stays on the boards, though each forgot it");
      for (const board of boards) await board.command("isolate 1");
      for (const [i, board] of boards.entries()) {
        if (states[i].root === "1") await board.command("root 0");
        await board.restart("wipe");
        await pause();
      }
    }
    // An earlier part may have silenced it (`quieten`), and nothing restarted it since.
    for (const board of boards) await board.command("isolate 0");
    // What a board said against a game that was not this part's.
    for (const board of boards) board.faults = board.faults.filter((line) => !/^TET ERROR/.test(line));
  }

  async #giveBack(lease) {
    this.#leases.delete(lease);
    await this.#broker.tool("release", { lease }).catch((error) => console.error(`lease ${lease}: ${error.message}`));
  }

  /** Gives everything back. A board that is left on as a root would take the devices of the next game. */
  async release() {
    clearInterval(this.timer);
    await this.forget().catch((error) => console.error(`the boards may be left in a game: ${error.message}`));
    for (const board of this.boards) board.close();
    for (const lease of [...this.#leases]) await this.#giveBack(lease);
    this.#broker?.child.kill();
  }
}

/** A part that the bench cannot play today. */
export class Missing extends Error {}

