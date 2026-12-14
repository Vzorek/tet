// The admin's side of `tet studio` (docs/admin-internals.md#tet-studio-and-tet-root): the project's workspace, and the root, in this process. The root is a
// board at a USB port, or this computer itself with a board at a USB port as its gateway.
import { link, mkdir, open, readFile, rename, rm, writeFile } from "node:fs/promises";
import { join } from "node:path";
import { Readable, Writable } from "node:stream";

const dist = new URL("../dist/", import.meta.url);
const adminRefusal = (status, error) => ({ status, body: { error } });

let hostModule;
/// The admin's WebAssembly for Node (admin/src/host_wasm.cpp), once.
function host() {
  hostModule ??= import(new URL("host/tet_host.js", dist).href).then(
    ({ default: create }) => create({ gateway: { write: () => false } }),
  );
  return hostModule;
}

/// Calls an export with texts, copied to the heap: a form or a workspace is too long for the stack.
function call(module, name, ...texts) {
  const pointers = texts.map((text) => {
    const size = module.lengthBytesUTF8(text) + 1,
      pointer = module._malloc(size);
    if (!pointer) throw Error("Out of memory");
    module.stringToUTF8(text, pointer, size);
    return pointer;
  });
  try {
    return module.UTF8ToString(module[name](...pointers));
  } finally {
    for (const pointer of pointers) module._free(pointer);
  }
}

/// The workspace in `<project>/.tet/admin/workspace.bin`, as the admin service keeps it: one command at a time.
export class AdminStore {
  constructor(folder) {
    this.folder = folder;
    this.last = Promise.resolve();
  }

  transact(command) {
    const run = this.last.then(() => this.#transact(command));
    this.last = run.catch(() => {});
    return run;
  }

  async #transact(command) {
    try {
      const path = join(this.folder, "workspace.bin");
      let snapshot = "";
      try {
        snapshot = await readFile(path, "utf8");
        if (!snapshot) throw Error("Unreadable or empty persisted workspace");
      } catch (e) {
        if (e.code !== "ENOENT") throw e;
      }
      const result = JSON.parse(call(await host(), "_admin_execute", snapshot, command));
      if (result.status === 200 && result.changed) {
        await mkdir(this.folder, { recursive: true });
        const staged = path + ".tmp",
          file = await open(staged, "w", 0o600);
        try {
          await file.writeFile(result.snapshot);
          await file.sync();
        } finally {
          await file.close();
        }
        await rename(staged, path);
      }
      result.snapshot = "";
      return result;
    } catch (e) {
      return { status: 503, changed: false, snapshot: "", error: String(e.message ?? e), artifact: "", state: null };
    }
  }
}

const opened = (port) =>
  new Promise((resolve, reject) => port.open((e) => (e ? reject(e) : resolve())));
const closed = (port) =>
  new Promise((resolve) => (port?.isOpen ? port.close(() => resolve()) : resolve()));

/// The fields of a `TET STATUS` line that say what the device is, or null for another line.
export function statusFields(line) {
  if (!line.startsWith("TET STATUS ")) return null;
  const fields = {};
  for (const [, key, value] of line.matchAll(/ (mac|root|gateway|capability|computer|link|plays)=(\S+)/g))
    fields[key] ??= value;
  return fields.mac ? fields : null;
}

/// The identity of the root on a computer whose gateway has the MAC `mac`, and the reverse: the locally administered bit
/// of its first byte flipped (gateway::root_identity in include/bricks/tet/radio/gateway.hpp).
export const rootIdentity = (mac) =>
  mac && /^[0-9a-f]{12}$/.test(mac) ? (parseInt(mac.slice(0, 2), 16) ^ 2).toString(16).padStart(2, "0") + mac.slice(2) : mac;

/// Says `line` to the device at `path`, and gives the first line it answers that `wanted` takes, within `ms`; null for
/// none. What `wanted` takes is what it returns.
export async function ask(SerialPort, path, line, wanted, ms = 2000) {
  const port = new SerialPort({ path, baudRate: 115200, autoOpen: false });
  try {
    await opened(port);
  } catch {
    return null;
  }
  try {
    return await new Promise((resolve) => {
      let pending = "";
      const timer = setTimeout(() => resolve(null), ms);
      port.on("data", (data) => {
        const lines = (pending + data.toString("latin1")).split("\n");
        pending = lines.pop().slice(-8192);
        for (const each of lines) {
          const value = wanted(each.replace(/\r$/, ""));
          if (value == null) continue;
          clearTimeout(timer);
          resolve(value);
        }
      });
      port.on("error", () => {});
      port.on("close", () => {
        clearTimeout(timer);
        resolve(null);
      });
      port.write(line + "\n");
    });
  } finally {
    await closed(port);
  }
}

/// What the device at `path` says it is in its `status`; null for no Tet device.
export const probe = (SerialPort, path, ms) => ask(SerialPort, path, "status", statusFields, ms);

/// A board as the root: its console, through the admin's own proxy (offline/root-link.js), opened anew when it fails.
async function boardRoot(SerialPort, path) {
  const [{ rootOver }, { default: factory }] = await Promise.all([
    import(new URL("shared.mjs", dist).href),
    import(new URL("web/deployment-core/root.js", dist).href),
  ]);
  let port = null;
  const root = await rootOver(factory, async () => {
    await closed(port);
    port = new SerialPort({ path, baudRate: 115200, autoOpen: false });
    await opened(port);
    const mine = port;
    mine.on("error", () => {});
    return { readable: Readable.toWeb(mine), writable: Writable.toWeb(mine), close: () => closed(mine) };
  });
  return {
    execute: (form) => root.execute(form),
    close: async () => {
      await root.close();
      await closed(port);
    },
  };
}

/// This computer as the root (computer/computer_root.hpp), its files in `directory`, its gateway the board at `path`, which
/// also plays if `plays`: each 20 ms what the port said is fed and the root runs; a port that is gone is opened again each
/// second.
async function computerRoot(SerialPort, path, directory, plays = false) {
  const module = await host();
  let port = null,
    opening = false,
    nextOpen = 0,
    chunks = [];
  module.gateway = {
    write(line) {
      if (!port?.isOpen) return false;
      port.write(line + "\n");
      return true;
    },
  };
  await mkdir(directory, { recursive: true });
  const why = call(module, "_computer_open", directory, plays ? "1" : "0");
  if (why) throw Error(why);
  const reopen = () => {
    opening = true;
    nextOpen = Date.now() + 1000;
    const next = new SerialPort({ path, baudRate: 115200, autoOpen: false });
    next.on("data", (data) => chunks.push(data));
    next.on("error", () => {});
    next.on("close", () => {
      if (port !== next) return;
      port = null;
      module._computer_lost();
    });
    opened(next).then(
      () => {
        port = next;
        opening = false;
      },
      () => {
        opening = false;
      },
    );
  };
  const feed = (bytes) => {
    const pointer = module._malloc(bytes.length);
    module.HEAPU8.set(bytes, pointer);
    try {
      module._computer_feed(pointer, bytes.length);
    } finally {
      module._free(pointer);
    }
  };
  const timer = setInterval(() => {
    if (!port && !opening && Date.now() >= nextOpen) reopen();
    for (const bytes of chunks.splice(0)) feed(bytes);
    module._computer_poll();
  }, 20);
  return {
    execute: async (form) => JSON.parse(call(module, "_computer_execute", form)),
    close: async () => {
      clearInterval(timer);
      module._computer_close();
      module.gateway = { write: () => false };
      const last = port;
      port = null;
      await closed(last);
    },
  };
}

/// The `serialport` package, loaded the first time a USB device is listed or opened: without its native part, which
/// not every computer has, the page is still served, and only USB says what is missing.
export const serialLoader = (load) => async () => {
  try {
    return await load();
  } catch (e) {
    throw Error("USB devices need the native part of the serialport package, which does not load here: " + (e.message ?? e));
  }
};
export const loadSerialPort = serialLoader(() => import("serialport"));

/// The root: the device at the USB as the root, or this computer with that device as its gateway, kept in
/// `<project>/.tet/admin/root.json` as `{ kind: "board" | "computer", port, mac, serial, ready, plays }`: `mac` is what the
/// root says it is (for this computer, the gateway's MAC with the local bit flipped), `serial` the USB serial number of its
/// port, `ready` whether its root has a game made ready, and `plays` whether the gateway also plays. One request to the
/// root at a time.
export class RootHost {
  /// `serial` gives `{ SerialPort, list }`, as the `serialport` package does, once asked; by default that package. With `port`, the
  /// device at the USB is the one at that serial port alone, which is not looked for among the ports the system lists.
  constructor(folder, serial = loadSerialPort, { port = null } = {}) {
    this.folder = folder;
    this.serial = serial;
    this.port = port;
    this.pick = null;
    this.root = null;
    this.last = Promise.resolve();
  }

  /// Takes up the root chosen last time. One with a game made ready is waited for, if it is not there.
  async start() {
    let pick;
    try {
      pick = JSON.parse(await readFile(join(this.folder, "root.json"), "utf8"));
      // At another port than the one given, only a root with a game made ready is waited for, at that one.
      if (this.port && pick.port !== this.port) {
        if (pick.ready) this.pick = RootHost.#picked(pick);
        return;
      }
      await this.#use(pick);
    } catch (e) {
      if (pick?.ready) this.pick = RootHost.#picked(pick);
      else if (e.code !== "ENOENT") process.emitWarning?.("The root chosen last time is not taken up: " + e.message);
    }
  }

  static #picked({ kind, port, mac = null, serial = null, ready = false, plays = false }) {
    return { kind, port, mac, serial, ready, plays: kind === "computer" && !!plays };
  }

  #queue(job) {
    const run = this.last.then(job);
    this.last = run.catch(() => {});
    return run;
  }

  /// A form of the admin page's `/api/root`: `{ status, body }`.
  execute(form) {
    return this.#queue(async () => {
      if (this.root) {
        const reply = await this.root.execute(form);
        if (reply.status !== 200 || !reply.body?.observed || (await this.#note(reply.body.observed))) return reply;
        await this.#close();
      }
      return JSON.parse(call(await host(), "_offline_execute", form));
    });
  }

  /// The root's status, or null if it does not answer.
  async #observed() {
    if (!this.root) return null;
    const { status, body } = await this.root.execute("op=status");
    const observed = status === 200 ? body.observed : null;
    if (!observed || (await this.#note(observed))) return observed;
    await this.#close();
    return null;
  }

  /// Keeps what the root says of its MAC and of a game made ready, whatever asked it, the page or the host; false for
  /// another device than the root with a game made ready, such as one plugged in at its port, which is not the root.
  async #note(observed) {
    if (!this.pick) return true;
    const { mac, ready } = this.pick;
    if (ready && mac && observed.mac && observed.mac !== mac) return false;
    if (mac !== (observed.mac || mac) || ready !== !!observed.loaded) {
      Object.assign(this.pick, { mac: observed.mac || mac, ready: !!observed.loaded });
      await this.#save();
    }
    return true;
  }

  /// The device at the USB, one at a time (docs/admin.md#the-root): the one the root uses while it is there, else the
  /// first that answers `status`, of the port given alone if one was. One that is the root or a gateway already is taken up as such; an ordinary one waits
  /// for `use`. Once the root has a game made ready, only the same device is: while it is gone, `missing` says which.
  /// `{ device: { port, mac, root, gateway, plays, capability } | null, use: "root" | "gateway" | "gateway-play" | null,
  /// changeable, missing? }`. A device's `mac` is the board's own, also for a gateway.
  device() {
    return this.#queue(() => this.#device());
  }

  async #device() {
    const { SerialPort, list = () => SerialPort.list() } = await this.serial();
    const listed = await list();
    const ports = this.port ? [this.port] : listed.filter((port) => port.vendorId).map(({ path }) => path);
    const observed = await this.#observed().catch(() => null);
    const answer = (device) => ({
      device,
      use: !device || device.port !== this.pick?.port ? null
        : this.pick.kind === "computer" ? (this.pick.plays ? "gateway-play" : "gateway") : device.root ? "root" : null,
      changeable: !this.pick?.ready && !observed?.loaded,
    });
    const described = (port, fields) => ({
      port, mac: fields.mac, root: fields.root === "1", gateway: fields.gateway === "1" || fields.gateway === "2",
      plays: fields.gateway === "2", capability: fields.capability ?? null,
    });
    if (this.pick && ports.includes(this.pick.port) && observed) {
      const computer = this.pick.kind === "computer";
      const gateway = computer && observed.root && observed.linked;
      return answer({
        port: this.pick.port,
        mac: computer ? rootIdentity(observed.mac) : observed.mac,
        root: !computer && observed.root,
        gateway,
        plays: gateway && !!observed.plays,
        capability: computer ? null : observed.capability,
      });
    }
    // This computer's root answers once its gateway has answered it.
    if (this.pick?.kind === "computer" && ports.includes(this.pick.port) && !observed)
      return answer({ port: this.pick.port, mac: null, root: false, gateway: false, plays: false, capability: null });
    // The root's port is gone, or holds a device its root cannot read, such as a gateway: the ports are asked.
    if (this.pick?.kind === "board") await this.#close();
    // A game is made ready: the root is the same device or none, found by its USB serial number or its MAC, at whatever port.
    if (this.pick?.ready) {
      const { serial, mac } = this.pick;
      const same = (port) => !!serial && listed.some((each) => each.path === port && each.serialNumber === serial);
      // A gateway says its own MAC; the root on this computer has the one derived from it.
      const board = this.pick.kind === "computer" ? rootIdentity(mac) : mac;
      for (const port of [...ports].sort((a, b) => same(b) - same(a))) {
        const fields = await probe(SerialPort, port);
        if (!same(port) && !(fields && (board ? fields.mac === board : port === this.pick.port))) continue;
        await this.#take({ ...this.pick, port });
        return answer(fields ? described(port, fields) : { port, mac: board, root: false, gateway: false, plays: false, capability: null });
      }
      return { ...answer(null), missing: { kind: this.pick.kind, port: this.pick.port, mac: board, serial } };
    }
    for (const port of ports) {
      if (port === this.pick?.port && this.root) continue;
      const fields = await probe(SerialPort, port);
      if (!fields) continue;
      const device = described(port, fields);
      if ((device.root || device.gateway) && !observed?.loaded)
        await this.#take({ kind: device.root ? "board" : "computer", port, mac: device.mac, plays: device.plays });
      return answer(device);
    }
    return answer(null);
  }

  /// Uses the device at the USB `as` the root, as this computer's gateway, or as a gateway that also plays
  /// (`gateway-play`), if the root has no game made ready yet: `{ status, body }`. A gateway used as the root is told
  /// `gateway 0` first; a gateway of the other kind is told its new mode by this computer's root, once it answers.
  use(as) {
    return this.#queue(async () => {
      if (as !== "root" && as !== "gateway" && as !== "gateway-play")
        return adminRefusal(400, "Use the device as the root, as the gateway, or as a gateway that plays");
      const observed = await this.#observed().catch(() => null);
      if (observed?.loaded || this.pick?.ready) return adminRefusal(409, "The root changes only before a game is made ready");
      const { device } = await this.#device();
      if (!device) return adminRefusal(409, "No device at the USB answers");
      const { SerialPort } = await this.serial();
      await this.#close();
      // A gateway is an ordinary device again before it can be a board's root: it restarts as one.
      if (as === "root" && device.gateway) {
        await ask(SerialPort, device.port, "gateway 0", (line) => (line.startsWith("TET READY ") ? line : null), 8000);
        // Its port may go and come back as it restarts.
        for (const end = Date.now() + 8000; Date.now() < end; await new Promise((resolve) => setTimeout(resolve, 300))) {
          const fields = await probe(SerialPort, device.port, 1000);
          if (fields && fields.gateway !== "1" && fields.gateway !== "2") break;
        }
      }
      await this.#take({ kind: as === "root" ? "board" : "computer", port: device.port, mac: device.mac, plays: as === "gateway-play" });
      return { status: 200, body: { use: as, port: device.port } };
    });
  }

  /// Stops waiting for the root with a game made ready that does not answer (docs/admin.md#the-root): the host forgets it,
  /// root.json included, and the next root or gateway at the USB is taken up as usual. The game stays where it was made
  /// ready. `{ status, body }`.
  forget() {
    return this.#queue(async () => {
      if (!this.pick?.ready) return adminRefusal(409, "No root is waited for");
      if (await this.#observed().catch(() => null)) return adminRefusal(409, "The root answers: it is not waited for");
      await this.#close();
      this.pick = null;
      await rm(join(this.folder, "root.json"), { force: true });
      return { status: 200, body: { use: null } };
    });
  }

  async #close() {
    await this.root?.close();
    this.root = null;
  }

  /// Uses `pick`, with the USB serial number of its port, and keeps it for the next start.
  async #take(pick) {
    const { SerialPort, list = () => SerialPort.list() } = await this.serial();
    const serial = (await list()).find((each) => each.path === pick.port)?.serialNumber ?? null;
    await this.#use({ ...pick, serial: serial ?? pick.serial ?? null });
    await this.#save();
  }

  async #save() {
    await mkdir(this.folder, { recursive: true });
    await writeFile(join(this.folder, "root.json"), JSON.stringify(this.pick) + "\n");
  }

  /// Opens the root of `pick`. If it does not open, the pick before stays: one with a game made ready is still waited for.
  async #use(pick) {
    const { SerialPort } = await this.serial();
    await this.root?.close();
    this.root = null;
    this.root =
      pick.kind === "computer"
        ? await computerRoot(SerialPort, pick.port, join(this.folder, "full-root"), pick.kind === "computer" && !!pick.plays)
        : await boardRoot(SerialPort, pick.port);
    this.pick = RootHost.#picked(pick);
  }

  close() {
    return this.#queue(async () => {
      await this.root?.close();
      this.root = null;
    });
  }
}

/// Whether process `pid` runs: one of another user's runs too.
function running(pid) {
  if (!Number.isInteger(pid) || pid <= 0) return false;
  try {
    process.kill(pid, 0);
    return true;
  } catch (e) {
    return e.code === "EPERM";
  }
}

/// Holds `folder`, the project's `.tet/admin/`, for this process, as the admin service holds its workspace
/// (docs/tet.md#one-tet-a-folder): `tet.lock` says who holds it, `{ pid, command, origin }`. One that a process holds that
/// still runs is refused, naming it; one whose process is gone is taken over. `{ say(fields), release() }`.
export async function holdFolder(folder, holder) {
  await mkdir(folder, { recursive: true });
  const path = join(folder, "tet.lock");
  let fields = { pid: process.pid, ...holder };
  // Written whole, then linked in its place: whoever reads it reads all of it, or there is none.
  const write = async (to) => {
    const staged = `${path}.${process.pid}.${Math.random().toString(36).slice(2)}.tmp`;
    await writeFile(staged, JSON.stringify(fields) + "\n", { mode: 0o600 });
    try {
      if (to === "new") await link(staged, path);
      else await rename(staged, path);
    } finally {
      await rm(staged, { force: true });
    }
  };
  for (let tries = 0; ; ++tries) {
    try {
      await write("new");
      break;
    } catch (e) {
      if (e.code !== "EEXIST") throw e;
    }
    let other = null, text = null;
    try {
      text = await readFile(path, "utf8");
      other = JSON.parse(text);
    } catch {}
    const refuse = (other) => {
      const who = other
        ? `${other.command ?? "Another tet"} (process ${other.pid}${other.origin ? ", at " + other.origin : ""})`
        : "Another tet";
      return Error(`${who} uses this folder already. Stop it first; if it does not run any more, delete ${path}.`);
    };
    if (!other || running(other.pid) || tries) throw refuse(other);
    // Taken over by moving it aside: of two that take it over at once, the one that moved another's new lock puts it back, and gives way.
    const aside = `${path}.${process.pid}.${Math.random().toString(36).slice(2)}.stale`;
    try {
      await rename(path, aside);
    } catch (e) {
      if (e.code === "ENOENT") continue;
      throw e;
    }
    const moved = await readFile(aside, "utf8").catch(() => null);
    if (moved !== text) {
      await link(aside, path).catch(() => {});
      await rm(aside, { force: true });
      let mover = null;
      try {
        mover = JSON.parse(moved);
      } catch {}
      throw refuse(mover);
    }
    await rm(aside, { force: true });
  }
  const mine = async () => {
    try {
      return JSON.parse(await readFile(path, "utf8")).pid === process.pid;
    } catch {
      return false;
    }
  };
  return {
    async say(more) {
      fields = { ...fields, ...more };
      if (await mine()) await write("replace");
    },
    async release() {
      if (await mine()) await rm(path, { force: true });
    },
  };
}

/// The page's files, which `tet studio` serves at `/admin/`.
export const adminWeb = new URL("admin/", dist);
