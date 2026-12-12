// The admin's side of `tet studio` (docs/admin-internals.md#tet-studio-and-tet-root): the project's workspace, and the root, in this process. The root is a
// board at a USB port, or this computer itself with a board at a USB port as its gateway.
import { mkdir, open, readFile, rename, writeFile } from "node:fs/promises";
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
  for (const [, key, value] of line.matchAll(/ (mac|root|gateway|capability|computer|link)=(\S+)/g))
    fields[key] ??= value;
  return fields.mac ? fields : null;
}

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

/// This computer as the root (computer/computer_root.hpp), its files in `directory`, its gateway the board at `path`:
/// each 20 ms what the port said is fed and the root runs; a port that is gone is opened again each second.
async function computerRoot(SerialPort, path, directory) {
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
  const why = call(module, "_computer_open", directory);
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
/// `<project>/.tet/admin/root.json` as `{ kind: "board", port }` or `{ kind: "computer", port }`. One request to the
/// root at a time.
export class RootHost {
  /// `serial` gives `{ SerialPort, list }`, as the `serialport` package does, once asked; by default that package.
  constructor(folder, serial = loadSerialPort) {
    this.folder = folder;
    this.serial = serial;
    this.pick = null;
    this.root = null;
    this.last = Promise.resolve();
  }

  /// Takes up the root chosen last time.
  async start() {
    try {
      const pick = JSON.parse(await readFile(join(this.folder, "root.json"), "utf8"));
      await this.#use(pick);
    } catch (e) {
      if (e.code !== "ENOENT") process.emitWarning?.("The root chosen last time is not taken up: " + e.message);
    }
  }

  #queue(job) {
    const run = this.last.then(job);
    this.last = run.catch(() => {});
    return run;
  }

  /// A form of the admin page's `/api/root`: `{ status, body }`.
  execute(form) {
    return this.#queue(async () => {
      if (this.root) return this.root.execute(form);
      return JSON.parse(call(await host(), "_offline_execute", form));
    });
  }

  /// The root's status, or null if it does not answer.
  async #observed() {
    if (!this.root) return null;
    const { status, body } = await this.root.execute("op=status");
    return status === 200 ? body.observed : null;
  }

  /// The device at the USB, one at a time (docs/admin.md#the-root): the one the root uses while it is there, else the
  /// first that answers `status`. One that is the root or a gateway already is taken up as such; an ordinary one waits
  /// for `use`. `{ device: { port, mac, root, gateway, capability } | null, use: "root" | "gateway" | null, changeable }`.
  device() {
    return this.#queue(() => this.#device());
  }

  async #device() {
    const { SerialPort, list = () => SerialPort.list() } = await this.serial();
    const ports = (await list()).filter((port) => port.vendorId).map(({ path }) => path);
    const observed = await this.#observed().catch(() => null);
    const answer = (device) => ({
      device,
      use: !device || device.port !== this.pick?.port ? null
        : this.pick.kind === "computer" ? "gateway" : device.root ? "root" : null,
      changeable: !observed?.loaded,
    });
    if (this.pick && ports.includes(this.pick.port) && observed) {
      const computer = this.pick.kind === "computer";
      return answer({
        port: this.pick.port,
        mac: observed.mac,
        root: !computer && observed.root,
        gateway: computer && observed.root && observed.linked,
        capability: computer ? null : observed.capability,
      });
    }
    // This computer's root answers once its gateway has answered it.
    if (this.pick?.kind === "computer" && ports.includes(this.pick.port) && !observed)
      return answer({ port: this.pick.port, mac: null, root: false, gateway: false, capability: null });
    // The root's port is gone, or holds a device its root cannot read, such as a gateway: the ports are asked.
    if (this.pick?.kind === "board") await this.#close();
    for (const port of ports) {
      if (port === this.pick?.port && this.root) continue;
      const fields = await probe(SerialPort, port);
      if (!fields) continue;
      const device = {
        port, mac: fields.mac, root: fields.root === "1", gateway: fields.gateway === "1", capability: fields.capability ?? null,
      };
      if ((device.root || device.gateway) && !observed?.loaded) await this.#take({ kind: device.root ? "board" : "computer", port });
      return answer(device);
    }
    return answer(null);
  }

  /// Uses the device at the USB `as` the root or as this computer's gateway, if the root has no game made ready yet:
  /// `{ status, body }`. A gateway used as the root is told `gateway 0` first.
  use(as) {
    return this.#queue(async () => {
      if (as !== "root" && as !== "gateway") return adminRefusal(400, "Use the device as the root or as the gateway");
      const observed = await this.#observed().catch(() => null);
      if (observed?.loaded) return adminRefusal(409, "The root changes only before a game is made ready");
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
          if (fields && fields.gateway !== "1") break;
        }
      }
      await this.#take({ kind: as === "root" ? "board" : "computer", port: device.port });
      return { status: 200, body: { use: as, port: device.port } };
    });
  }

  async #close() {
    await this.root?.close();
    this.root = null;
  }

  /// Uses `pick`, and keeps it for the next start.
  async #take(pick) {
    await this.#use(pick);
    await mkdir(this.folder, { recursive: true });
    await writeFile(join(this.folder, "root.json"), JSON.stringify(this.pick) + "\n");
  }

  async #use(pick) {
    const { SerialPort } = await this.serial();
    await this.root?.close();
    this.root = null;
    this.pick = null;
    this.root =
      pick.kind === "computer"
        ? await computerRoot(SerialPort, pick.port, join(this.folder, "full-root"))
        : await boardRoot(SerialPort, pick.port);
    this.pick = { kind: pick.kind, port: pick.port };
  }

  close() {
    return this.#queue(async () => {
      await this.root?.close();
      this.root = null;
    });
  }
}

/// The page's files, which `tet studio` serves at `/admin/`.
export const adminWeb = new URL("admin/", dist);
