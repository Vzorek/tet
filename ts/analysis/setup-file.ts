import ts from "typescript";
import { callOf, type Call } from "./authoring.js";
import type { Definition, Step } from "./definition.js";
import type { SetupKey } from "./game-model.js";
import type { RuntimePackage } from "./runtime-package.js";
import { utf8Length } from "./setup-keys.js";
import { dirname, resolve } from "./virtual-path.js";

// Setup files (docs/setups.md): each `createSetup` the definition made, with its `setParams` and the link calls of the
// classes it materialized, checked against the built game as a root checks a setup (setup_validation.hpp), and written
// as the admin page's setup: its game values, device rows and card rows as the setup form takes them
// (admin/src/core.cpp).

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
  /**
   * One device row a line: `name=NAME|[colour=N] [marking=N]|MAC class [key=value ...]`, or
   * `manual[=MIN-[MAX]] class [key=value ...]` for a class whose devices the organizer links by hand.
   */
  devices: string;
  /** One card row a line: `uid=UID|[colour=N] [marking=N] class [key=value ...]`. */
  cards: string;
}

export const setupFileCode = 1024;
const maxRows = 32;
const maxNameBytes = 32;

/** Where a problem is: a call of the setup file, and a path into its arguments. */
interface At { readonly call: Call; readonly path: readonly Step[] }
type Problem = (at: At, message: string) => void;
const into = (at: At, ...steps: Step[]): At => ({ call: at.call, path: [...at.path, ...steps] });

/** The setups the definition declared, or none if one does not fit the game; its problems go to `diagnostics`. */
export function readSetups(definition: Definition, game: RuntimePackage, diagnostics: ts.Diagnostic[]): BuiltSetup[] {
  const setups: BuiltSetup[] = [];
  const numbers = new Map<number, string>();
  let failed = false;
  const problem: Problem = (at, message) => {
    failed = true;
    const node = definition.node({ call: at.call, path: at.path });
    const file = node.getSourceFile();
    diagnostics.push({ file, start: node.getStart(file), length: node.getWidth(file), code: setupFileCode, source: "GAME",
      category: ts.DiagnosticCategory.Error, messageText: message });
  };
  for (const call of definition.trace.statements.filter(item => item.kind === "createSetup")) {
    const built = readSetup(call, definition, game, problem);
    if (!built) continue;
    const other = numbers.get(built.number);
    if (other) problem({ call, path: [{ arg: 1 }, { key: "number" }] }, `Setup number ${built.number} is also ${other}'s: each setup has its own.`);
    numbers.set(built.number, built.file);
    setups.push(built);
  }
  return failed ? [] : setups;
}

/** A link call of a materialized class. */
interface Link { readonly call: Call; readonly method: string; readonly className: string }

function readSetup(setupCall: Call, definition: Definition, game: RuntimePackage, problem: Problem): BuiltSetup | undefined {
  const options = setupCall.args[1];
  // From the project's folder: that of its tsconfig.json.
  const config = definition.program.getCompilerOptions().configFilePath;
  const base = typeof config === "string" ? dirname(resolve(config)).replace(/\/$/, "") + "/" : "/";
  const path = resolve(definition.node(setupCall).getSourceFile().fileName);
  const file = path.startsWith(base) ? path.slice(base.length) : path.replace(/^\/+/, "");
  const top: At = { call: setupCall, path: [{ arg: 1 }] };
  if (!plain(options)) {
    problem({ call: setupCall, path: [] }, "createSetup takes the game's module and an object: its number, and its name if it likes.");
    return;
  }
  const number = options.number;
  if (!Number.isInteger(number) || (number as number) < 1 || (number as number) > 0xffff) {
    problem(into(top, { key: "number" }), "A setup's number is from 1 to 65535.");
  }
  const name = options.name ?? file.replace(/^.*\//, "").replace(/\.[cm]?tsx?$/, "");
  if (typeof name !== "string" || !name || utf8Length(name) > 96 || /[\u0000-\u001f\u007f-\u009f]/.test(name)) {
    problem(into(top, { key: "name" }), "A setup's name is 1 to 96 bytes of text, on one line.");
  }

  // This setup's calls, in the order the file made them.
  const own = (call: Call) => callOf(call.owner) === setupCall;
  const calls = definition.trace.calls;
  const paramCalls = calls.filter(call => call.kind === "Setup.setParams" && own(call));
  const classes = new Map(game.classes.filter(item => !item.root).map(item => [item.name, item]));
  const materialized = new Map<Call, string | undefined>();
  for (const call of calls.filter(item => item.kind === "Setup.materialize" && own(item))) {
    const declared = callOf(call.args[0]);
    const className = declared?.kind === "DeviceClass" && plain(declared.args[0]) ? declared.args[0].name : undefined;
    if (typeof className !== "string" || !classes.has(className)) {
      problem({ call, path: [{ arg: 0 }] }, "materialize takes a class of the game: setup.materialize(rules.player).");
      materialized.set(call, undefined);
    } else if ([...materialized.values()].includes(className)) {
      problem({ call, path: [{ arg: 0 }] }, `Class ${className} is materialized twice: link all its devices through one.`);
      materialized.set(call, undefined);
    } else materialized.set(call, className);
  }
  const links: Link[] = [];
  for (const call of calls) {
    const owner = callOf(call.owner);
    if (!owner || !materialized.has(owner) || !call.kind.startsWith("Materialized.")) continue;
    const className = materialized.get(owner);
    if (className) links.push({ call, method: call.kind.slice("Materialized.".length), className });
  }

  const keys = new Map(game.keys.map(key => [key.name, key]));
  const byKey = new Map(game.keys.map(key => [key.key, key]));
  const lists = new Map<string, readonly string[]>();
  const words: string[] = [];

  // The lists of names first: a value that picks one of them may name it.
  if (paramCalls.length > 1) problem({ call: paramCalls[1], path: [] }, "A setup calls setParams once, with all the game's values.");
  const paramCall = paramCalls[0];
  const valuesAt: At = paramCall ? { call: paramCall, path: [{ arg: 0 }] } : { call: setupCall, path: [] };
  const values = paramCall?.args[0] ?? {};
  if (!plain(values)) problem(valuesAt, "setParams takes an object of the game's values by name.");
  const given = plain(values) ? Object.entries(values).filter(([, value]) => value !== undefined) : [];
  for (const [name, value] of given) {
    const key = keys.get(name);
    if (key?.kind !== "names") continue;
    const at = into(valuesAt, { key: name });
    if (!Array.isArray(value) || !value.every(item => typeof item === "string")) {
      problem(at, `${name} is a list of names: ["A", "B"].`);
      continue;
    }
    if (value.length < key.min || value.length > key.max) {
      problem(at, `${name} has ${value.length} names; the game takes ${key.min} to ${key.max}.`);
    }
    value.forEach((item: string, index) => {
      if (!item || utf8Length(item) > maxNameBytes || /[\s,]/.test(item)) {
        problem(into(at, { index }), `A name of ${name} is 1 to ${maxNameBytes} bytes, without spaces or commas.`);
      } else if (value.indexOf(item) !== index) problem(into(at, { index }), `${name} has ${item} twice.`);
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
    const at = into(valuesAt, { key: name });
    const value = plain(values) ? values[name] : undefined;
    const nodes = lists.get(graph.nodes);
    if (value === undefined) {
      problem(valuesAt, `The setup needs the game's ${name}, its links as pairs of ${graph.nodes}: ["A-B", "B-C"].`);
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
        problem(into(at, { index }), `A link of ${name} is two names of ${graph.nodes} with a '-' between: ${nodes.join(", ")}.`);
      } else if (a === b) problem(into(at, { index }), `${item} links ${ends[0]} to itself.`);
      else if (links[a].has(ends[1])) problem(into(at, { index }), `${name} links ${ends[0]} and ${ends[1]} twice: a link works both ways.`);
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
    const at = into(valuesAt, { key: name });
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
      problem(valuesAt, `The setup needs the game's ${key.name}: give it in setup.setParams.`);
    }
  }

  const rowKeys = (className: string) => (classes.get(className)?.requiredKeys ?? [])
    .map(key => byKey.get(key)!).filter(key => key && !key.source);
  /**
   * The values the setup tool works out for a row (`SetupKey.derived`): a name's position in its list, from the
   * device's name, and a node's neighbours, from the graph; as `key=value` words.
   */
  const derivedValues = (deviceName: string | undefined, className: string, at: At): string[] => {
    const derived = rowKeys(className).filter(key => key.derived);
    const positions = new Map<string, number>();
    const out: string[] = [];
    for (const key of derived) {
      if (!key.derived || !("from" in key.derived)) continue;
      const list = lists.get(key.derived.names);
      const position = deviceName !== undefined ? list?.indexOf(deviceName) ?? -1 : -1;
      if (!list) continue;
      if (position < 0) {
        problem(at, `Class ${className} reads ${key.name} from the device's name, which must be one of ${key.derived.names}: ${list.join(", ")}: link it with linkByName.`);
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
  /** A link's values against its class's, as `key=value` words. */
  const rowValues = (link: Link, rowValues: unknown, deviceName: string | undefined, at: At): string[] => {
    const out: string[] = [];
    const taken = rowKeys(link.className);
    const rowGiven = plain(rowValues) ? Object.entries(rowValues).filter(([, value]) => value !== undefined) : [];
    if (rowValues !== undefined && !plain(rowValues)) problem(at, "A link's values are an object of values by name.");
    for (const [name, value] of rowGiven) {
      const key = taken.find(item => item.name === name);
      const where = into(at, { key: name });
      if (key?.derived) {
        problem(where, "from" in key.derived ? `${name} comes from the device's name: the link does not give it.`
          : `${name} comes from the setup's ${key.derived.graph}: the link does not give it.`);
        continue;
      }
      if (!key) {
        const known = keys.get(name);
        problem(where, known ? `${name} is not this link's: ${whose(known)}; class ${link.className} does not take it.`
          : `The game has no setup value ${name}.`);
        continue;
      }
      const n = valueOf(key, value, lists, where, problem);
      if (n !== undefined) out.push(`${name}=${n}`);
    }
    for (const key of rowKeys(link.className)) {
      if (!key.derived && !rowGiven.some(([name]) => name === key.name)) problem(at, `Class ${link.className} needs ${key.name} in its values.`);
    }
    out.push(...derivedValues(deviceName, link.className, at));
    return out;
  };
  /** The identifier keys of the class, whose labels the link must match by. */
  const identifiers = (className: string) => (classes.get(className)?.requiredKeys ?? [])
    .map(key => byKey.get(key)!).filter(key => key?.source === "identifier");
  /** A colour and marking of a link, as row words. */
  const markerWords = (link: Link, at: At, guest: boolean): { words: string[]; colour?: number } | undefined => {
    const arg = link.call.args[0];
    const fields: [string, unknown, At][] = link.method === "linkByColour" ? [["colour", arg, at]]
      : link.method === "linkByMarking" ? [["marking", arg, at]]
      : plain(arg) ? [["colour", arg.colour, into(at, { key: "colour" })], ["marking", arg.marking, into(at, { key: "marking" })]]
      : [];
    if (!fields.length) {
      problem(at, "linkByMarker takes { colour, marking }.");
      return;
    }
    const out: string[] = [];
    let colour: number | undefined;
    for (const [field, value, where] of fields) {
      // A device's colour 0 and marking 0 are what it has when never given them: a device row names neither, so that it
      // never links a device by its defaults (docs/devices.md#colour-and-marking).
      const most = field === "colour" ? 0xff : 0xffff, least = guest ? 0 : 1;
      if (!Number.isInteger(value) || (value as number) < least || (value as number) > most) {
        problem(where, guest ? `A ${field} is from 0 to ${most}.`
          : `A device's ${field} is from 1 to ${most}: ${field} 0 is what a device has when never given one.`);
        return;
      }
      if (field === "colour") colour = value as number;
      out.push(`${field}=${value}`);
    }
    return { words: out, colour };
  };

  const devices: string[] = [];
  const cards: string[] = [];
  const seen = new Set<string>();
  const manual = new Set<string>();
  for (const link of links) {
    const at: At = { call: link.call, path: [{ arg: 0 }] };
    const valuesAtLink: At = { call: link.call, path: [{ arg: 1 }] };
    const guest = !!classes.get(link.className)?.guest;
    const arg = link.call.args[0];
    if (link.method === "linkManually") {
      if (guest) problem({ call: link.call, path: [] }, `Class ${link.className} is a guest class: cards are not linked by hand.`);
      else if (manual.has(link.className)) problem({ call: link.call, path: [] }, `Class ${link.className} is linked by hand twice.`);
      else {
        manual.add(link.className);
        const counts = arg === undefined ? {} : arg;
        const min = plain(counts) ? counts.min ?? 1 : undefined, max = plain(counts) ? counts.max : undefined;
        const whole = (n: unknown) => Number.isInteger(n) && (n as number) >= 0 && (n as number) <= 0xffff;
        if (!plain(counts) || !whole(min) || (max !== undefined && (!whole(max) || (max as number) < (min as number)))) {
          problem(at, "linkManually takes { min, max }: whole numbers up to 65535, min at most max.");
          continue;
        }
        const first = min === 1 && max === undefined ? "manual" : `manual=${min}-${max ?? ""}`;
        devices.push([first, link.className, ...rowValues(link, link.call.args[1], undefined, valuesAtLink)].join(" "));
      }
      continue;
    }
    if (guest ? link.method === "linkByName" || link.method === "linkByMac" : link.method === "linkByUid") {
      problem({ call: link.call, path: [] }, guest ? `Class ${link.className} is a guest class: link its cards by uid, colour or marking.`
        : `Class ${link.className} is no guest class: link its devices by name, colour, marking or MAC.`);
      continue;
    }
    let match: string[] | undefined;
    let deviceName: string | undefined;
    let colour: number | undefined;
    if (link.method === "linkByName") {
      if (typeof arg !== "string" || !/^[-A-Za-z0-9_]{1,12}$/.test(arg)) problem(at, "A device's name is 1 to 12 letters, digits, '-' or '_'.");
      else { match = [`name=${arg}`]; deviceName = arg; }
    } else if (link.method === "linkByMac" || link.method === "linkByUid") {
      const digits = typeof arg === "string" ? arg.replace(/[:-]/g, "").toLowerCase() : "";
      if (link.method === "linkByMac" && (!/^[0-9a-f]{12}$/.test(digits) || /^(0{12}|f{12})$/.test(digits))) {
        problem(at, "A MAC is 12 hexadecimal digits, not all 0 or all f.");
      } else if (link.method === "linkByUid" && !/^[0-9a-f]{12}$/.test(digits)) {
        problem(at, "A card's uid is 12 hexadecimal digits, without the 04 at its start.");
      } else match = [link.method === "linkByMac" ? digits : `uid=${digits}`];
    } else {
      const marker = markerWords(link, at, guest);
      if (marker) { match = marker.words; colour = marker.colour; }
    }
    if (!match) continue;
    const id = `${guest ? "card" : "device"} ${match.join(" ")}`;
    if (seen.has(id)) problem({ call: link.call, path: [] }, `Two links have ${match.join(" ")}: the second would never match.`);
    seen.add(id);
    for (const key of identifiers(link.className)) {
      const fits = deviceName !== undefined ? key.labels.some(label => label.label === deviceName)
        : colour !== undefined && key.labels.some(label => label.value === colour);
      if (!fits) {
        problem({ call: link.call, path: [] }, `Class ${link.className} reads ${key.name} from the name or colour it is linked by, ` +
          `which must be one of ${key.labels.map(label => `${label.label} (${label.value})`).join(", ")}.`);
      }
    }
    const rowWords = rowValues(link, link.call.args[1], deviceName, valuesAtLink);
    (guest ? cards : devices).push([...match, link.className, ...rowWords].join(" "));
  }
  if (devices.length - manual.size > maxRows) problem({ call: setupCall, path: [] }, `A setup links at most ${maxRows} devices by name, colour, marking or MAC.`);
  if (cards.length > maxRows) problem({ call: setupCall, path: [] }, `A setup links at most ${maxRows} cards by uid, colour or marking.`);

  return { file, number: number as number, name: name as string, game: game.name, values: words.join(" "),
    devices: devices.join("\n"), cards: cards.join("\n") };
}

/** Where a key's value comes from, for a message. */
function whose(key: SetupKey): string {
  return key.kind === "names" || key.source === "game" ? "the game's values give it"
    : key.source === "identifier" ? "it comes from the name or colour a link is by" : "a link's values give it";
}

/** A value as the number the setup holds: a label or a name named, a flag as 0 or 1, in its range. */
function valueOf(key: SetupKey, value: unknown, lists: ReadonlyMap<string, readonly string[]>, at: At, problem: Problem): number | undefined {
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
