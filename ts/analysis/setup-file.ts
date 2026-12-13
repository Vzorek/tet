import ts from "typescript";
import type { Call } from "./authoring.js";
import type { Definition, Step } from "./definition.js";
import type { SetupKey } from "./game-model.js";
import type { RuntimePackage } from "./runtime-package.js";
import { utf8Length } from "./setup-keys.js";
import { dirname, resolve } from "./virtual-path.js";

// Setup files (docs/setups.md): each `defineSetup` call the definition made, checked against the built game as a root
// checks a setup (setup_validation.hpp), and written as the admin page's setup: its game values, device rows and card
// rows as the setup form takes them (admin/src/core.cpp).

/** A setup that fits its game, in the setup form's words. */
export interface BuiltSetup {
  /** The setup file, from the project's folder. */
  file: string;
  number: number;
  name: string;
  /** The game's name. */
  game: string;
  /** `key=value` and `names=A,B` words. */
  values: string;
  /** One device row a line: `MAC|name=NAME [class] [key=value ...]`. */
  devices: string;
  /** One card row a line: `uid=UID|[colour=N] [marking=N] class [key=value ...]`. */
  cards: string;
}

export const setupFileCode = 1024;
const maxRows = 32;
const maxNameBytes = 32;

/** The setups the definition declared, or none if one does not fit the game; its problems go to `diagnostics`. */
export function readSetups(definition: Definition, game: RuntimePackage, diagnostics: ts.Diagnostic[]): BuiltSetup[] {
  const setups: BuiltSetup[] = [];
  const numbers = new Map<number, string>();
  let failed = false;
  for (const call of definition.trace.statements.filter(item => item.kind === "defineSetup")) {
    const problem = (path: readonly Step[], message: string) => {
      failed = true;
      const node = definition.node({ call, path: [{ arg: 1 }, ...path] });
      const file = node.getSourceFile();
      diagnostics.push({ file, start: node.getStart(file), length: node.getWidth(file), code: setupFileCode, source: "GAME",
        category: ts.DiagnosticCategory.Error, messageText: message });
    };
    const built = readSetup(call, definition, game, problem);
    if (!built) continue;
    const other = numbers.get(built.number);
    if (other) problem([{ key: "number" }], `Setup number ${built.number} is also ${other}'s: each setup has its own.`);
    numbers.set(built.number, built.file);
    setups.push(built);
  }
  return failed ? [] : setups;
}

type Problem = (path: readonly Step[], message: string) => void;

function readSetup(call: Call, definition: Definition, game: RuntimePackage, problem: Problem): BuiltSetup | undefined {
  const declaration = call.args[1];
  // From the project's folder: that of its tsconfig.json.
  const config = definition.program.getCompilerOptions().configFilePath;
  const base = typeof config === "string" ? dirname(resolve(config)).replace(/\/$/, "") + "/" : "/";
  const path = resolve(definition.node(call).getSourceFile().fileName);
  const file = path.startsWith(base) ? path.slice(base.length) : path.replace(/^\/+/, "");
  if (!plain(declaration)) {
    problem([], "defineSetup takes the game's module and an object: its number, values, devices and cards.");
    return;
  }
  const number = declaration.number;
  if (!Number.isInteger(number) || (number as number) < 1 || (number as number) > 0xffff) {
    problem([{ key: "number" }], "A setup's number is from 1 to 65535.");
  }
  const name = declaration.name ?? file.replace(/^.*\//, "").replace(/\.[cm]?tsx?$/, "");
  if (typeof name !== "string" || !name || utf8Length(name) > 96 || /[\u0000-\u001f\u007f-\u009f]/.test(name)) {
    problem([{ key: "name" }], "A setup's name is 1 to 96 bytes of text, on one line.");
  }

  const keys = new Map(game.keys.map(key => [key.name, key]));
  const byKey = new Map(game.keys.map(key => [key.key, key]));
  const lists = new Map<string, readonly string[]>();
  const words: string[] = [];

  // The lists of names first: a value that picks one of them may name it.
  const values = declaration.values ?? {};
  if (!plain(values)) problem([{ key: "values" }], "values is an object of the game's values by name.");
  const given = plain(values) ? Object.entries(values).filter(([, value]) => value !== undefined) : [];
  for (const [name, value] of given) {
    const key = keys.get(name);
    if (key?.kind !== "names") continue;
    const at: Step[] = [{ key: "values" }, { key: name }];
    if (!Array.isArray(value) || !value.every(item => typeof item === "string")) {
      problem(at, `${name} is a list of names: ["A", "B"].`);
      continue;
    }
    if (value.length < key.min || value.length > key.max) {
      problem(at, `${name} has ${value.length} names; the game takes ${key.min} to ${key.max}.`);
    }
    value.forEach((item: string, index) => {
      if (!item || utf8Length(item) > maxNameBytes || /[\s,]/.test(item)) {
        problem([...at, { index }], `A name of ${name} is 1 to ${maxNameBytes} bytes, without spaces or commas.`);
      } else if (value.indexOf(item) !== index) problem([...at, { index }], `${name} has ${item} twice.`);
    });
    lists.set(name, value);
    words.push(`${name}=${value.join(",")}`);
  }
  // The graphs (`setup.graph`), which the setup tool expands into the rows of their nodes, and the devices never see.
  const graphs = new Map<string, { nodes: string; edges: number; links?: Set<string>[] }>();
  for (const key of game.keys) {
    if (key.derived && "graph" in key.derived) graphs.set(key.derived.graph, { nodes: key.derived.nodes, edges: key.derived.edges });
  }
  for (const [name, graph] of graphs) {
    const at: Step[] = [{ key: "values" }, { key: name }];
    const value = plain(values) ? values[name] : undefined;
    const nodes = lists.get(graph.nodes);
    if (value === undefined) {
      problem([{ key: "values" }], `The setup needs the game's ${name}, its links as pairs of ${graph.nodes}: ["A-B", "B-C"].`);
      continue;
    }
    if (!Array.isArray(value) || !value.every(item => typeof item === "string")) {
      problem(at, `${name} is a list of links, each two names of ${graph.nodes}: ["A-B", "B-C"].`);
      continue;
    }
    if (value.length > graph.edges) problem(at, `${name} has ${value.length} links; the game takes at most ${graph.edges}.`);
    if (!nodes) continue;
    const links = nodes.map(() => new Set<string>());
    value.forEach((item: string, index) => {
      const ends = item.split("-");
      const [a, b] = ends.map(end => nodes.indexOf(end));
      if (ends.length !== 2 || a < 0 || b < 0) {
        problem([...at, { index }], `A link of ${name} is two names of ${graph.nodes} with a '-' between: ${nodes.join(", ")}.`);
      } else if (a === b) problem([...at, { index }], `${item} links ${ends[0]} to itself.`);
      else if (links[a].has(ends[1])) problem([...at, { index }], `${name} links ${ends[0]} and ${ends[1]} twice: a link works both ways.`);
      else {
        links[a].add(ends[1]);
        links[b].add(ends[0]);
      }
    });
    // Each link is in the rows of both its ends.
    nodes.forEach((node, i) => {
      for (const other of links[i]) {
        if (!links[nodes.indexOf(other)].has(node)) throw new Error(`setup.graph ${name}: ${node}-${other} is one-sided`);
      }
    });
    graph.links = links;
  }
  for (const [name, value] of given) {
    const key = keys.get(name);
    const at: Step[] = [{ key: "values" }, { key: name }];
    if (key?.kind === "names" || graphs.has(name)) continue;
    if (!key) problem(at, `The game has no setup value ${name}.`);
    else if (key.source !== "game") problem(at, `${name} is not the whole game's: ${whose(key)}.`);
    else {
      const n = valueOf(key, value, lists, at, problem);
      if (n !== undefined) words.push(`${name}=${n}`);
    }
  }
  for (const key of game.keys) {
    if ((key.kind === "names" || key.source === "game") && !given.some(([name]) => name === key.name)) {
      problem([{ key: "values" }], `The setup needs the game's ${key.name}.`);
    }
  }

  const classes = new Map(game.classes.filter(item => !item.root).map(item => [item.name, item]));
  const rowKeys = (className: string) => (classes.get(className)?.requiredKeys ?? [])
    .map(key => byKey.get(key)!).filter(key => key && !key.source);
  /** The row keys of the resident classes a row without a class may play, each once. */
  const residentKeys = () => [...new Set([...classes.values()].filter(item => !item.guest).flatMap(item => rowKeys(item.name)))];
  /**
   * The values the setup tool works out for a row (`SetupKey.derived`): a name's position in its list, from the row's
   * name, and a node's neighbours, from the graph; as `key=value` words. A row without a class gets those of every
   * resident class that its name gives; a name in none of their lists is a problem only for a row of a class that
   * reads it.
   */
  const derivedValues = (row: Record<string, unknown>, className: string | undefined, at: Step[]): string[] => {
    const derived = (className ? rowKeys(className) : residentKeys()).filter(key => key.derived);
    const positions = new Map<string, number>();
    const out: string[] = [];
    for (const key of derived) {
      if (!key.derived || !("from" in key.derived)) continue;
      const list = lists.get(key.derived.names);
      const position = typeof row.name === "string" ? list?.indexOf(row.name) ?? -1 : -1;
      if (!list) continue;
      if (position < 0) {
        if (!className) continue;
        problem(at, `Class ${className} reads ${key.name} from the device's name, which must be one of ${key.derived.names}: ${list.join(", ")}.`);
        continue;
      }
      positions.set(key.name, position);
      out.push(`${key.name}=${position}`);
    }
    for (const key of derived) {
      if (!key.derived || !("graph" in key.derived)) continue;
      const node = positions.get(key.derived.node);
      const links = graphs.get(key.derived.graph)?.links;
      const nodes = lists.get(key.derived.nodes);
      if (node === undefined || !links || !nodes) continue;
      let bits = 0;
      for (const other of links[node]) bits |= 1 << nodes.indexOf(other);
      out.push(`${key.name}=${bits >>> 0}`);
    }
    return out;
  };
  /** The row's values against its class's (none: any resident class's), as `key=value` words. */
  const rowValues = (row: Record<string, unknown>, className: string | undefined, at: Step[]): string[] => {
    const out: string[] = [];
    const taken = className ? rowKeys(className) : residentKeys();
    const rowGiven = plain(row.values) ? Object.entries(row.values).filter(([, value]) => value !== undefined) : [];
    if (row.values !== undefined && !plain(row.values)) problem([...at, { key: "values" }], "values is an object of values by name.");
    for (const [name, value] of rowGiven) {
      const key = taken.find(item => item.name === name);
      const where: Step[] = [...at, { key: "values" }, { key: name }];
      if (key?.derived) {
        problem(where, "from" in key.derived ? `${name} comes from the device's name: the row does not give it.`
          : `${name} comes from the setup's ${key.derived.graph}: the row does not give it.`);
        continue;
      }
      if (!key) {
        const known = keys.get(name);
        problem(where, known ? `${name} is not this row's: ${whose(known)}${className ? `; class ${className} does not take it` : ""}.`
          : `The game has no setup value ${name}.`);
        continue;
      }
      const n = valueOf(key, value, lists, where, problem);
      if (n !== undefined) out.push(`${name}=${n}`);
    }
    for (const key of className ? rowKeys(className) : []) {
      if (!key.derived && !rowGiven.some(([name]) => name === key.name)) problem(at, `Class ${className} needs ${key.name} in its row.`);
    }
    out.push(...derivedValues(row, className, at));
    return out;
  };
  /** The labels of the identifier keys of the class, which the row must match by. */
  const identifiers = (className: string) => (classes.get(className)?.requiredKeys ?? [])
    .map(key => byKey.get(key)!).filter(key => key?.source === "identifier");

  const devices: string[] = [];
  const deviceRows = declaration.devices ?? [];
  if (!Array.isArray(deviceRows)) problem([{ key: "devices" }], "devices is a list of rows.");
  else {
    if (deviceRows.length > maxRows) problem([{ key: "devices" }], `A setup has at most ${maxRows} device rows.`);
    const seen = new Set<string>();
    deviceRows.forEach((row: unknown, index) => {
      const at: Step[] = [{ key: "devices" }, { index }];
      if (!plain(row)) return problem(at, "A device row is an object: { name } or { mac }, its class and values.");
      let match: string | undefined;
      if ((row.mac === undefined) === (row.name === undefined)) problem(at, "A device row has a name or a mac, not both.");
      else if (row.mac !== undefined) {
        const mac = typeof row.mac === "string" ? row.mac.replace(/[:-]/g, "").toLowerCase() : "";
        if (!/^[0-9a-f]{12}$/.test(mac) || /^(0{12}|f{12})$/.test(mac)) {
          problem([...at, { key: "mac" }], "A MAC is 12 hexadecimal digits, not all 0 or all f.");
        } else match = mac;
      } else if (typeof row.name !== "string" || !/^[-A-Za-z0-9_]{1,12}$/.test(row.name)) {
        problem([...at, { key: "name" }], "A device's name is 1 to 12 letters, digits, '-' or '_'.");
      } else match = `name=${row.name}`;
      if (match && seen.has(match)) problem(at, `Two device rows have ${match}.`);
      if (match) seen.add(match);
      const className = row.class;
      if (className !== undefined && (typeof className !== "string" || classes.get(className)?.guest !== undefined || !classes.has(className))) {
        problem([...at, { key: "class" }], typeof className === "string" && classes.get(className)?.guest
          ? `Class ${className} is a guest class, which cards play.` : `The game has no device class ${String(className)}.`);
        return;
      }
      for (const key of className ? identifiers(className) : []) {
        if (typeof row.name !== "string" || !key.labels.some(label => label.label === row.name)) {
          problem(at, `Class ${className} reads ${key.name} from the device's name, which must be one of ${key.labels.map(label => label.label).join(", ")}.`);
        }
      }
      const values = rowValues(row, className as string | undefined, at);
      if (match) devices.push([match, ...className ? [className] : [], ...values].join(" "));
    });
  }

  const cards: string[] = [];
  const cardRows = declaration.cards ?? [];
  if (!Array.isArray(cardRows)) problem([{ key: "cards" }], "cards is a list of rows.");
  else {
    if (cardRows.length > maxRows) problem([{ key: "cards" }], `A setup has at most ${maxRows} card rows.`);
    const uids = new Set<string>();
    cardRows.forEach((row: unknown, index) => {
      const at: Step[] = [{ key: "cards" }, { index }];
      if (!plain(row)) return problem(at, "A card row is an object: { uid } or { colour, marking }, its class and values.");
      const match: string[] = [];
      if (row.uid !== undefined) {
        const uid = typeof row.uid === "string" ? row.uid.replace(/[:-]/g, "").toLowerCase() : "";
        if (row.colour !== undefined || row.marking !== undefined) problem(at, "A card row has a uid, or a colour and marking, not both.");
        else if (!/^[0-9a-f]{12}$/.test(uid)) problem([...at, { key: "uid" }], "A card's uid is 12 hexadecimal digits, without the 04 at its start.");
        else if (uids.has(uid)) problem(at, `Two card rows have uid ${uid}.`);
        else { uids.add(uid); match.push(`uid=${uid}`); }
      } else {
        for (const [field, most] of [["colour", 0xff], ["marking", 0xffff]] as const) {
          const value = row[field];
          if (value === undefined) continue;
          if (!Number.isInteger(value) || (value as number) < 0 || (value as number) > most) {
            problem([...at, { key: field }], `A card's ${field} is from 0 to ${most}.`);
          } else match.push(`${field}=${value}`);
        }
        if (row.colour === undefined && row.marking === undefined) problem(at, "A card row has a uid, a colour or a marking.");
      }
      const className = row.class;
      if (typeof className !== "string" || !classes.get(className)?.guest) {
        problem([...at, { key: "class" }], typeof className === "string" && classes.has(className)
          ? `Class ${className} is no guest class: cards cannot play it.` : `A card row names a guest class of the game.`);
        return;
      }
      for (const key of identifiers(className)) {
        if (!key.labels.some(label => label.value === row.colour)) {
          problem(at, `Class ${className} reads ${key.name} from the card's colour, which must be one of ${key.labels.map(label => label.value).join(", ")}.`);
        }
      }
      const values = rowValues(row, className, at);
      if (match.length) cards.push([...match, className, ...values].join(" "));
    });
  }

  return { file, number: number as number, name: name as string, game: game.name, values: words.join(" "),
    devices: devices.join("\n"), cards: cards.join("\n") };
}

/** Where a key's value comes from, for a message. */
function whose(key: SetupKey): string {
  return key.kind === "names" || key.source === "game" ? "the game's values give it"
    : key.source === "identifier" ? "it comes from a device's name or a card's colour" : "a device's or card's row gives it";
}

/** A value as the number the setup holds: a label or a name named, a flag as 0 or 1, in its range. */
function valueOf(key: SetupKey, value: unknown, lists: ReadonlyMap<string, readonly string[]>, at: Step[], problem: Problem): number | undefined {
  let n: number | undefined;
  if (key.names) {
    const list = lists.get(key.names);
    n = typeof value === "string" ? list?.indexOf(value) : typeof value === "number" ? value : undefined;
    if (n === undefined || n < 0 || !Number.isInteger(n) || (list && n >= list.length)) {
      problem(at, `${key.name} is one of the names ${key.names}${list ? `: ${list.join(", ")}` : ""}, or its number from 0.`);
      return;
    }
    return n;
  }
  if (typeof value === "boolean") n = key.kind === "flag" ? Number(value) : undefined;
  else if (typeof value === "string") n = key.labels.find(label => label.label === value)?.value;
  else if (typeof value === "number") n = value;
  if (n === undefined || !Number.isInteger(n) || n < key.min || n > key.max) {
    const labels = key.labels.length ? `, or one of ${key.labels.map(label => label.label).join(", ")}` : "";
    problem(at, key.kind === "flag" ? `${key.name} is true or false.` : `${key.name} is a whole number from ${key.min} to ${key.max}${labels}.`);
    return;
  }
  if (key.labels.length && !key.labels.some(label => label.value === n)) {
    problem(at, `${key.name} is one of ${key.labels.map(label => `${label.label} (${label.value})`).join(", ")}.`);
    return;
  }
  return n;
}

function plain(value: unknown): value is Record<string, unknown> {
  return typeof value === "object" && value !== null && !Array.isArray(value);
}

/** A scenario's device, as `scenarioValues` reads it (docs/tutorial.md#scenariojson). */
interface ScenarioDevice {
  className?: string;
  identifier?: string;
  values?: Record<string, number>;
}

/**
 * A scenario with the values a setup tool works out for a row (docs/tutorial.md#scenariojson), as the setup file's rows
 * get them (`derivedValues`): each device with an `identifier` gets, of its class or, without one, of every class a
 * device may play, the position of its identifier in a list read by `setup.fromIdentifier`, and, for a graph the
 * scenario's values give as links (`"network": ["A-B", "B-C"]`), the bits of its node's neighbours. A list the
 * scenario does not give is the simulator's: "1", "2" and so on, as few as the game takes. A value the device gives
 * itself must be the one worked out. The graphs leave the values, as they go to no device.
 * @throws Error Naming a link or a value that does not fit.
 */
export function scenarioValues<S extends { values?: Record<string, unknown>; devices: readonly ScenarioDevice[] }>(
  game: RuntimePackage, scenario: S): S {
  const values = scenario.values ?? {};
  const lists = new Map<string, readonly string[]>();
  for (const key of game.keys.filter(item => item.kind === "names")) {
    const given = values[key.name];
    lists.set(key.name, Array.isArray(given) ? given.map(String) : Array.from({ length: key.min }, (_, i) => String(i + 1)));
  }
  // Of each graph the scenario gives: per node, the bits of the nodes it links to.
  const graphs = new Map<string, number[]>();
  for (const key of game.keys) {
    if (!key.derived || !("graph" in key.derived) || graphs.has(key.derived.graph)) continue;
    const { graph, nodes: listName } = key.derived;
    const given = values[graph];
    const nodes = lists.get(listName) ?? [];
    if (given === undefined) continue;
    if (!Array.isArray(given)) throw new Error(`${graph} is a list of links, each two names of ${listName}: ["A-B", "B-C"]`);
    const bits = nodes.map(() => 0);
    for (const link of given) {
      const ends = String(link).split("-");
      const [a, b] = ends.map(end => nodes.indexOf(end));
      if (ends.length !== 2 || a < 0 || b < 0 || a === b) {
        throw new Error(`${link} is not a link of ${graph}: two names of ${listName} with a '-' between: ${nodes.join(", ")}`);
      }
      bits[a] |= 1 << b;
      bits[b] |= 1 << a;
    }
    graphs.set(graph, bits.map(item => item >>> 0));
  }

  const byKey = new Map(game.keys.map(key => [key.key, key]));
  const residents = game.classes.filter(item => !item.root && !item.guest);
  const keysOf = (className: string | undefined) => [...new Set((className ? residents.filter(item => item.name === className)
    : residents).flatMap(item => item.requiredKeys.map(key => byKey.get(key)!).filter(key => key?.derived)))];
  const devices = scenario.devices.map(device => {
    if (!device.identifier) return device;
    const derived = keysOf(device.className);
    const out: Record<string, number> = {};
    for (const key of derived) {
      if (key.derived && "from" in key.derived) {
        const position = lists.get(key.derived.names)?.indexOf(device.identifier) ?? -1;
        if (position >= 0) out[key.name] = position;
      }
    }
    for (const key of derived) {
      if (!key.derived || !("graph" in key.derived)) continue;
      const node = out[key.derived.node];
      const bits = graphs.get(key.derived.graph);
      if (node !== undefined && bits) out[key.name] = bits[node];
    }
    for (const [name, value] of Object.entries(out)) {
      const given = device.values?.[name];
      if (given !== undefined && given !== value) {
        throw new Error(`${device.identifier}'s ${name} is ${value}, from its identifier and the scenario's values; it gives ${given}`);
      }
    }
    return Object.keys(out).length ? { ...device, values: { ...device.values, ...out } } : device;
  });
  const kept = Object.fromEntries(Object.entries(values).filter(([name]) => !graphs.has(name)));
  return { ...scenario, ...scenario.values ? { values: kept } : {}, devices };
}
