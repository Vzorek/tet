/**
 * Boards plugged into this computer, without benchd (devices/README.md#from-the-browser): $TET_BOARDS_MAP says which board plays which type. All that
 * is here is read from /sys and /proc: nothing opens a port, as that alone resets some boards.
 */
import { readFile, readdir, readlink, realpath } from "node:fs/promises";
import { basename, dirname, join } from "node:path";
import { types } from "./identify.mjs";

const sys = () => process.env.TET_BOARDS_SYS ?? "/sys", dev = () => process.env.TET_BOARDS_DEV ?? "/dev";
const text = (file) => readFile(file, "utf8").then((found) => found.trim(), () => "");
const list = (folder) => readdir(folder).catch(() => []);
const plain = (mac) => mac.replaceAll(":", "").toLowerCase();

/** The serial ports there are now: `{ name, path, socket, serial, native, what, ids }`. `name` changes whenever a board is plugged in; `socket`, where in the hub it is, does not. */
export async function ports() {
  const ids = {}, out = [];

  for (const id of await list(join(dev(), "serial/by-id"))) (ids[basename(await readlink(join(dev(), "serial/by-id", id)))] ??= []).push(id);

  for (const name of (await list(join(sys(), "class/tty"))).filter((one) => /^tty(ACM|USB)\d+$/.test(one))) {
    let at = await realpath(join(sys(), "class/tty", name, "device")).catch(() => "/");
    while (at !== "/" && !(await text(join(at, "idVendor")))) at = dirname(at);
    if (at === "/") continue;
    const id = `${await text(join(at, "idVendor"))}:${await text(join(at, "idProduct"))}`, serial = await text(join(at, "serial"));
    out.push({ name, path: join(dev(), name), socket: basename(at), serial, native: id === "303a:1001", what: `${id} ${await text(join(at, "product"))}`, ids: ids[name] ?? [] });
  }

  return out;
}

/**
 * The map of $TET_BOARDS_MAP: `{ boards: { <type>: [board, ...] }, never: [serial, ...] }`, each board the serial of its own USB, which is its MAC, or
 * `{ id, mac }` or `{ socket, mac }` for one behind a bridge, which has no MAC to show. @throws Error If it says anything twice, or too little.
 */
export function parseMap(json) {
  const { boards = {}, never = [], ...odd } = JSON.parse(json), out = {}, seen = new Set(), off = new Set(never.map(plain));
  const no = (why) => { throw Error(`the map of boards: ${why}`); };
  if (Object.keys(odd).length) no(`it has "boards" and "never", not ${Object.keys(odd).join(", ")}`);

  for (const [type, given] of Object.entries(boards)) {
    if (!(type in types)) no(`${type} is none of ${Object.keys(types).join(", ")}`);
    out[type] = [given].flat().map((one) => {
      const { serial, id, socket, mac = serial, ...more } = typeof one === "string" ? { serial: one } : one, said = `${type} ${JSON.stringify(one)}`;
      if (Object.keys(more).length || [serial, id, socket].filter(Boolean).length !== 1) no(`${said}: give one of "serial", "id" and "socket", with the "mac"`);
      if ([serial, id, socket].some((value) => /\/|^tty/.test(value ?? ""))) no(`${said}: a port's number changes, give its serial, its name in /dev/serial/by-id or its socket`);
      if (mac !== undefined && !/^([0-9a-f]{2}:?){6}$/i.test(mac)) no(`${said}: ${serial ? "a serial that is no MAC, give its id or socket" : "its mac is no MAC"}`);
      for (const key of [mac && plain(mac), id, socket].filter(Boolean)) {
        if (off.has(key)) no(`${said} is under "never"`);
        if (seen.has(key)) no(`${key} is there twice`);
        seen.add(key);
      }
      return { serial, id, socket, mac: mac && plain(mac) };
    });
  }

  return { boards: out, never: [...off] };
}

/** The port of a board of the map among `there`: `{ port }`, or `{ why }` there is none to take; `console`, which USB its firmware answers at. */
export function findPort(there, { serial, id, socket }, type, never = [], console = types[type].console) {
  const found = serial ? there.filter((port) => port.native && plain(port.serial) === plain(serial)) : socket ? there.filter((port) => port.socket === socket) : there.filter((port) => port.ids.includes(id));
  const name = serial ?? id ?? `socket ${socket}`;

  if (found.length !== 1) return { why: found.length ? `${name} has ${found.length} ports` : `${name} is not plugged in` };
  const [port] = found;
  if (never.includes(plain(port.serial))) return { why: `${name} is the board ${port.serial}, which is under "never"` };

  // Two bridges of a kind without a serial share one name, which then leads to either.
  const like = there.filter((other) => other.what === port.what && other.serial === port.serial);
  if (id && like.length > 1) return { why: `${like.length} ports have the name ${id}: give the socket, one of ${like.map((one) => one.socket).join(", ")}` };
  if (port.native !== (console === "usb"))
    return { why: `${name} is ${port.native ? "the chip's own USB" : "a bridge"}, and a ${type} has its console at ${port.native ? "its UART: plug in its other connector, with the bridge" : "the chip's own USB"}` };
  return { port };
}

/** The programs that have `path` open, of those this user may see. */
export async function openers(path) {
  const real = await realpath(path), out = [];

  for (const pid of (await list("/proc")).filter((one) => /^\d+$/.test(one)))
    for (const fd of await list(`/proc/${pid}/fd`))
      if ((await readlink(`/proc/${pid}/fd/${fd}`).catch(() => "")) === real) { out.push(`${await text(`/proc/${pid}/comm`)} (${pid})`); break; }

  return out;
}

/** How console.py and bench.mjs name a board for a whole run, whatever number its port gets: by its serial, or where it is plugged in. */
export const keyOf = (port) => (port.native ? `usb:serial=${port.serial}` : `usb:socket=${port.socket}`);

/** The path a key of `keyOf` has now. */
export async function pathOf(key) {
  const [, by, value] = /^usb:(serial|socket)=(.+)$/.exec(key);
  return (await ports()).find((port) => port[by] === value)?.path ?? null;
}
