import type { Message } from "esbuild";
import ts from "typescript";
import { deviceEvents, deviceReadings, familyMembers, type DeviceEventTable } from "./device-types.js";
import { tableLine, type GameModel, type SetupKey } from "./game-model.js";
import { valueWidth } from "./layout.js";
import { resolve } from "./virtual-path.js";

// The device adapter build shared by the filesystem build (adapter-bundle.ts) and Studio's in-memory build
// (browser-game.ts): tables, shim, validation, lowering and poll isolation. Bundling and the load probe are the
// platform's (`AdapterPlatform`), so this module needs no Node API.

/** Diagnostic code for device adapter build failures. */
export const adapterDiagnosticCode = 1004;

/** One declared device adapter entry file for a (class, device type) pair. */
export interface AdapterEntry {
  className: string;
  deviceType: string;
  path: string;
  node?: ts.Node;
}

/**
 * Where a value is and how an adapter reads it, `[index, kind]`: a field's index and 0 for a number, 1 for a Flag, 2 for
 * a container; an LVar's target index and 3, or 4 for a Flag; a shared value's slot and 5, or 6 for a Flag. A Flag reads
 * as a boolean, the class's own and the game's alike.
 */
export type AdapterRead = [number, number];

/** A `keyed` or `indexed` value of the game, as an adapter reads it (`game.state.global.teams`, docs/screens.md). */
export interface AdapterEntries {
  /** How many entries there may be. */
  room: number;
  /** The setup key of the list of setup names that names the entries, if the setup does. */
  list?: number;
  /** Their names, if the game fixes them. */
  fixed?: string[];
  /** Fixed names the adapter reads as properties, `teams.red`. */
  named?: string[];
  /** Each field: an LVar's [target index, 3 or 4], whose slot is the entry; or [the first entry's slot, 5], one slot an entry. */
  fields: Record<string, AdapterRead>;
}

/** What a device adapter can name: its own class's events, and the state its device has, in the groups of the rules. */
export interface AdapterTables {
  className: string;
  /** By event: its code and its inputs, a 6-byte id one input like any other. */
  events: Record<string, [number, number]>;
  /** By name; a `setup.key` param of a list of setup names has the list's setup key third, for its `name()`. */
  params: Record<string, AdapterRead | [number, number, number]>;
  /** The class's own state by group, its own Flags and Sums among it; `global` also has the game's values. */
  local: Record<string, AdapterRead>;
  neighborhood: Record<string, AdapterRead>;
  /** A guest's has none of the game's values: it shows none (docs/state.md). */
  global: Record<string, AdapterRead>;
  /** The game's `keyed` and `indexed` values by name, which a guest shows none of. */
  entries: Record<string, AdapterEntries>;
  /** A name of the class's `global` state that is also a value of the game's: an adapter could not tell them apart. */
  clash?: string;
  /** Its device adapters run on its hosts, whose screens name a card's events (docs/screens.md). */
  guest: boolean;
  /** Its scheduled events by name -> the field of their due time. */
  scheduled: Record<string, number>;
  /** Physical field names in index order: what the poll function returns. */
  physical: string[];
  /**
   * The game's lasting timeline events by name, which `game.lasting.<name>.active(where)` tests: the type, and each
   * datum's byte offset and width in its data (docs/sessions.md#lasting-events). A guest has none.
   */
  lasting: Record<string, { type: number; fields: Record<string, [number, number]> }>;
}

export interface AdapterBundleOptions {
  /** Compiler options of the game project, used to type-check TypeScript device adapters. */
  compilerOptions: ts.CompilerOptions;
  /** Game declaration files; device adapters may import only types from them. */
  logicFiles: readonly string[];
  /** Authoring declaration files; imports of these resolve to the device adapter shim. */
  authoringFiles: readonly string[];
  /** Probe time limit per bundle, in milliseconds. */
  probeTimeoutMs?: number;
  /** Compiler host for type-checking TypeScript device adapters; TypeScript's own (the filesystem) by default. */
  compilerHost?: ts.CompilerHost;
}

export interface BundledAdapter {
  className: string;
  deviceType: string;
  code: string;
}

export function adapterTables(game: GameModel): AdapterTables {
  const tables: AdapterTables = {
    className: game.classInfo?.name ?? "game", events: {}, params: {}, local: {}, neighborhood: {}, global: {}, entries: {},
    guest: game.guest !== undefined,
    scheduled: {}, physical: (game.physical ?? []).map(field => field.name), lasting: {},
  };
  for (const note of game.guest ? [] : (game.package?.timelineEvents ?? []).filter(item => item.lasts !== undefined)) {
    const fields: Record<string, [number, number]> = {};
    let offset = 0;
    for (const datum of note.data) {
      const width = valueWidth(datum.max);
      if (datum.count === 1) fields[datum.name] = [offset, width];
      offset += datum.count * width;
    }
    tables.lasting[note.name] = { type: note.code, fields };
  }
  const later = new Set(game.operations.map(operation => operation.next));
  for (const [index, operation] of game.operations.entries()) {
    // The runtime makes onEnter and onLeave events when neighbors come and go, and ticks; the device adapter cannot.
    // An event that branches is submitted by its name as its first arm; the runtime tries the next arms.
    if (operation.encounter || operation.tick || later.has(index + 1)) continue;
    // The device records reads (observe) itself, after the inputs the device adapter supplies.
    const inputs = (operation.captures ?? []).filter(capture => capture.payloadWord && !capture.observe);
    tables.events[operation.event ?? operation.name] = [index + 1, inputs.reduce((sum, capture) => sum + capture.count, 0)];
  }
  const keys = game.package?.keys ?? [];
  const listKey = (name: string | undefined) => keys.find(key => key.kind === "names" && key.name === name)?.key;
  const group = (scope: string | undefined) => scope === "neighborhood" || scope === "global" ? tables[scope] : tables.local;
  for (const [index, field] of game.fields.entries()) {
    const kind = Number(field.codecKind === "flag");
    if (field.name.endsWith("__due")) tables.scheduled[field.name.slice(0, -"__due".length)] = index;
    else if (field.section === "params") {
      const list = listKey(field.names);
      tables.params[field.name] = list === undefined ? [index, kind] : [index, kind, list];
    } else group(field.scope)[field.name] = [index, kind];
  }
  for (const [index, container] of (game.containers ?? []).entries()) tables.local[container.name] = [index, 2];
  const nested = (value: string): AdapterEntries => {
    const declared = game.package?.nested?.find(item => item.name === value);
    const list = listKey(declared?.list);
    return tables.entries[value] ??= { room: declared?.room ?? 0, ...list !== undefined ? { list } : {},
      ...declared?.fixed ? { fixed: declared.fixed } : {}, fields: {} };
  };
  const shown = (name: string, read: AdapterRead): void => {
    if (name in tables.global) tables.clash ??= name;
    tables.global[name] = read;
  };
  for (const [index, target] of game.targets.entries()) {
    if (target.scope !== "environment") group(target.scope)[target.name] = [index, target.kind === "flag" ? 4 : 3];
    else if (tables.guest) continue;
    else if (!target.slots) shown(target.name, [index, target.kind === "flag" ? 4 : 3]);
    else {
      const [value, field] = [target.name.slice(0, target.name.indexOf(".")), target.name.slice(target.name.indexOf(".") + 1)];
      nested(value).fields[field] = [index, target.kind === "flag" ? 4 : 3];
    }
  }
  if (!tables.guest) {
    for (const [index, { name, kind, nested: entry }] of (game.package?.shared ?? []).entries()) {
      const read: AdapterRead = [index, kind === "Flag" ? 6 : 5];
      if (!entry) shown(name, read);
      else if (entry.entry === 0) nested(entry.name.slice(0, entry.name.indexOf("."))).fields[entry.name.slice(entry.name.indexOf(".") + 1)] = read;
    }
  }
  return tables;
}

/**
 * The tables of one bundle: only the events, values, entries and timers whose names its code writes out, as a word
 * anywhere in it, so that a device makes nothing for what its adapter never reads (docs/screens.md). A name the code
 * only computes, `state["in" + i]`, is not listed, and reads undefined.
 */
export function readTables(tables: AdapterTables, code: string): AdapterTables {
  const words = new Set(code.match(/[A-Za-z_$][\w$]*/g));
  const pick = <T>(record: Record<string, T>): Record<string, T> =>
    Object.fromEntries(Object.entries(record).filter(([name]) => words.has(name)));
  const entries: Record<string, AdapterEntries> = {};
  for (const [name, value] of Object.entries(pick(tables.entries))) {
    const named = value.fixed?.filter(item => words.has(item));
    entries[name] = { ...value, fields: pick(value.fields), ...named?.length ? { named } : {} };
  }
  return { ...tables, events: pick(tables.events), params: pick(tables.params), local: pick(tables.local),
    neighborhood: pick(tables.neighborhood), global: pick(tables.global), entries, scheduled: pick(tables.scheduled),
    lasting: pick(tables.lasting) };
}

// Has the runtime make the device adapter's `game` (`JsGame::adapter_game`) and registers its functions: `adapter` (`on`,
// where the runtime finds a hardware event's handler, `JsGame::adapter_input`), `renderer` with the adapter's
// `context`, its `ctx`, which is fresh in each run as the runtime loads the adapter anew for each, and, with definePoll,
// `poller`, which gets the hardware's readings and returns the physical fields. mQuickJS cannot seal an object: the
// build refuses a key the context lacks instead. Every adapter carries this, so all it can is in the runtime.
export const shim = `
var __tet = __mjaculusModules["tet-bayou"];
function __tetLasting(game) {
  var all = game.lasting || {};
  Object.keys(all).forEach(function (name) {
    var event = all[name];
    event.active = function (where) {
      var tests = [];
      Object.keys(where || {}).forEach(function (key) {
        var place = event.fields[key];
        if (!place) throw new Error("No datum " + key);
        tests.push(place.offset, place.width, where[key]);
      });
      return __tet.active(event.type, tests) > 0;
    };
  });
  return game;
}
export function defineAdapter(factory) {
  var adapter = factory(__tetLasting(__tet.game(__tetClass)));
  __tet.adapter(adapter.on);
  __tet.renderer(adapter.render, adapter, adapter.context);
}
export function definePoll(poll) { __tet.poller(poll, __tetClass); }
`;

/**
 * A class's tables as the runtime reads them (`JsGame::adapter_game`), a line each, its words separated by tabs:
 * `events <name> <code>`; `local`, `neighborhood` or `global`, then `<name> <index> <kind>` (`AdapterRead`); `params`
 * the same and a list's setup key; `entries <value> <room> <list's setup key, or 0> <fixed names...>`, then
 * `entry <value> <field> <index> <kind>` for each field and `named <value> <name>` for each fixed name read as a
 * property; `scheduled <name> <field>`; `physical <names...>`; `lasting <name> <type>`, then `<datum> <offset> <width>`
 * for each of its data.
 */
export function tableText(tables: AdapterTables): string {
  return [
    ...Object.entries(tables.events).map(([name, [code]]) => ["events", name, code]),
    ...(["local", "neighborhood", "global", "params"] as const).flatMap(part =>
      Object.entries(tables[part]).map(([name, entry]) => [part, name, ...entry])),
    ...Object.entries(tables.entries).flatMap(([name, value]) => [
      ["entries", name, value.room, value.list ?? 0, ...value.fixed ?? []],
      ...Object.entries(value.fields).map(([field, entry]) => ["entry", name, field, ...entry]),
      ...(value.named ?? []).map(item => ["named", name, item]),
    ]),
    ...Object.entries(tables.scheduled).map(([name, field]) => ["scheduled", name, field]),
    ...tables.physical.length ? [["physical", ...tables.physical]] : [],
    ...Object.entries(tables.lasting).map(([name, { type, fields }]) =>
      ["lasting", name, type, ...Object.entries(fields).flatMap(([field, place]) => [field, ...place])]),
  ].map(tableLine).join("\n");
}

/**
 * The `game` the runtime makes of `text` (`tableText`), for a bundle loaded outside it; `native` has the `read`, `lvar`
 * and `gameTime` it uses, `gameLeft` if it knows of a scheduled pause, `paused` if the game is, `guest` the guest on the
 * reader, and `names` a list of setup names by its setup key. It names nothing of this module: the browser's probe sends
 * its source to a worker.
 */
export function adapterGame(text: string,
  native: { read(...at: number[]): any; lvar?(index: number, slot: number): number; gameTime(): number;
    gameLeft?(): number | undefined; paused?(): boolean; guest?(): object | undefined;
    names?(list: number): readonly string[] | undefined;
    active?(type: number, tests: readonly number[]): number }): any {
  const due: Record<string, number> = {};
  const state: any = {};
  const game: any = { events: {}, state, params: {}, time: { get: () => native.gameTime() },
    left: { get: () => native.gameLeft?.() },
    paused: { get: () => native.paused?.() ?? false }, provisioning: { get: () => false }, guest: { get: () => native.guest?.() },
    scheduled: (name: string) => {
      if (!(name in due)) throw new Error("No timer " + name);
      return { get: () => native.read(due[name]) || undefined };
    } };
  const value = (at: number, kind: number, slot = 0): any => kind === 2
    ? { size: () => native.read(at, 0, 0), at: (i: number) => native.read(at, 1, i), last: () => native.read(at, 2, 0),
      has: (v: number) => native.read(at, 3, v) }
    : { get: () => kind === 5 ? native.read(at + slot, 5) : kind === 6 ? native.read(at + slot, 5) !== 0 : kind === 4 ? native.lvar!(at, slot) !== 0
      : kind === 3 ? native.lvar!(at, slot) : kind === 1 ? native.read(at) !== 0 : native.read(at) };
  const entries: Record<string, { room: number; list: number; fixed: string[]; fields: [string, number, number][] }> = {};
  // Without the setup's names, as `JsGame` before `setup_names`, a list's entries are its room's, by index.
  const names = (of: { room: number; list: number; fixed: string[] }): readonly string[] => of.fixed.length ? of.fixed
    : (of.list ? native.names?.(of.list) : undefined) ?? Array.from({ length: of.room }, (_, i) => String(i));
  const entry = (of: { fields: [string, number, number][] }, slot: number): any =>
    Object.fromEntries(of.fields.map(([field, at, kind]) => [field, value(at, kind, slot)]));
  const slotOf = (of: { room: number; list: number; fixed: string[] }, key: number | string): number => {
    const known = names(of);
    // A name without the setup's reads the first entry, as a value the setup would give reads 0; a device has them.
    const slot = typeof key === "string" ? known.indexOf(key) : key;
    if (!Number.isInteger(slot) || slot < 0 || slot >= Math.min(known.length, of.room)) throw new Error("No entry " + key);
    return slot;
  };
  for (const line of text.split("\n")) {
    const [part, name, ...words] = line.split("\t");
    const [at, kind] = words.map(Number);
    if (part === "events") game.events[name] = (...inputs: number[]) => [at, ...inputs];
    else if (part === "scheduled") due[name] = at;
    else if (part === "local" || part === "neighborhood" || part === "global") (state[part] ??= {})[name] = value(at, kind);
    else if (part === "params") {
      game.params[name] = value(at, kind);
      if (words[2] !== undefined) game.params[name].name = () => native.names?.(Number(words[2]))?.[native.read(at)];
    } else if (part === "entries") {
      const of = entries[name] = { room: at, list: kind, fixed: words.slice(2), fields: [] };
      (state.global ??= {})[name] = {
        get: (key: number | string) => entry(of, slotOf(of, key)),
        entries: () => names(of).slice(0, of.room).map((item, index) => ({ name: item, index, value: entry(of, index) })),
      };
    } else if (part === "entry") entries[name].fields.push([words[0], Number(words[1]), Number(words[2])]);
    else if (part === "named") state.global[name][words[0]] = entry(entries[name], entries[name].fixed.indexOf(words[0]));
    else if (part === "lasting") {
      const fields: Record<string, [number, number]> = {};
      for (let i = 1; i + 2 < words.length; i += 3) fields[words[i]] = [Number(words[i + 1]), Number(words[i + 2])];
      (game.lasting ??= {})[name] = { type: at, fields, active: (where: Record<string, number> = {}) =>
        (native.active?.(at, Object.entries(where).flatMap(([key, value]) => {
          if (!fields[key]) throw new Error("No datum " + key);
          return [...fields[key], value];
        })) ?? 0) > 0 };
    }
  }
  return game;
}

/** How a platform bundles one device adapter's entry with esbuild, and loads the result once in isolation. */
export interface AdapterPlatform {
  bundle(entry: string, logic: ReadonlySet<string>, authoring: ReadonlySet<string>,
    otherEntries: ReadonlyMap<string, string>): Promise<{ code: string; inputs: string[] }>;
  /** Loads the bundle against a recording stub (see `probeVerdict`); undefined when it loads correctly. `events`: its device's, if known. */
  probe(code: string, timeoutMs: number, events?: readonly string[], uses?: readonly ContextUse[]):
    string | undefined | Promise<string | undefined>;
}

export async function bundleAdapters(
  entries: readonly AdapterEntry[], classes: readonly AdapterTables[], options: AdapterBundleOptions, platform: AdapterPlatform,
): Promise<{ adapters: BundledAdapter[]; diagnostics: ts.Diagnostic[] }> {
  const diagnostics: ts.Diagnostic[] = [];
  const report = (message: string, node?: ts.Node): void => { diagnostics.push(adapterDiagnostic(message, node)); };
  const byClass = new Map(classes.map(tables => [tables.className, tables]));
  const owners = new Map<string, string>();
  const seen = new Set<string>();
  for (const entry of entries) {
    const label = `${entry.className}:${entry.deviceType}`;
    if (!byClass.has(entry.className)) report(`Device adapter ${label} names unknown device class "${entry.className}".`, entry.node);
    if (!entry.deviceType) report(`Device adapter for class "${entry.className}" has an empty device type.`, entry.node);
    if (seen.has(label)) report(`Duplicate device adapter for class "${entry.className}" on device type "${entry.deviceType}".`, entry.node);
    seen.add(label);
    const path = resolve(entry.path);
    const owner = owners.get(path);
    if (owner !== undefined && owner !== entry.className) {
      report(`${path} is the device adapter of class "${owner}"; class "${entry.className}" cannot use it.`, entry.node);
    }
    owners.set(path, entry.className);
    const clash = byClass.get(entry.className)?.clash;
    if (clash !== undefined) {
      report(`Device adapter ${label}: class "${entry.className}" has a global field "${clash}", and the game a value ` +
        `"${clash}": its adapter would read both as game.state.global.${clash}. Rename one.`, entry.node);
    }
  }
  if (diagnostics.length) return { adapters: [], diagnostics };

  const typed = [...owners.keys()].filter(path => /\.[mc]?tsx?$/.test(path));
  const program = typed.length ? ts.createProgram(typed, { ...options.compilerOptions, noEmit: true }, options.compilerHost) : undefined;
  const logic = new Set(options.logicFiles.map(file => resolve(file)));
  const authoring = new Set(options.authoringFiles.map(file => resolve(file)));
  if (program) {
    diagnostics.push(...ts.getPreEmitDiagnostics(program).filter(item =>
      item.category === ts.DiagnosticCategory.Error && (!item.file || !logic.has(resolve(item.file.fileName)))));
    if (diagnostics.length) return { adapters: [], diagnostics };
  }

  const adapters: BundledAdapter[] = [];
  for (const entry of entries) {
    const tables = byClass.get(entry.className)!;
    const label = `${entry.className}:${entry.deviceType}`;
    const otherEntries = new Map([...owners].filter(([, owner]) => owner !== entry.className));
    let bundled: { code: string; inputs: string[] };
    try {
      bundled = await platform.bundle(resolve(entry.path), logic, authoring, otherEntries);
    } catch (error) {
      const messages = (error as { errors?: Message[] }).errors;
      if (!messages) throw error;
      for (const message of messages) report(`Device adapter ${label}: ${formatMessage(message)}`, entry.node);
      continue;
    }
    const uses: ContextUse[] = [];
    if (program) {
      const files = new Set(bundled.inputs);
      const events = tables.guest ? undefined : deviceEvents(entry.deviceType);
      const words = new Set(bundled.code.match(/[A-Za-z_$][\w$]*/g));
      const readings = tables.guest ? undefined : deviceReadings(entry.deviceType);
      for (const problem of eventUses(program, files, authoring, tables, events, uses, entry.deviceType, words, readings)) diagnostics.push(problem);
    }
    const isolation = pollIsolation(bundled.code);
    for (const problem of isolation.problems) report(`Device adapter ${label}: ${problem}`, entry.node);
    if (tables.physical.length && !isolation.polls) {
      report(`Device adapter ${label}: class "${entry.className}" declares physical state, so its device adapter must ` +
        `report it with definePoll.`, entry.node);
    }
    if (isolation.polls && !tables.physical.length) {
      report(`Device adapter ${label}: class "${entry.className}" declares no physical state, so it has no poll function.`,
        entry.node);
    }
    if (isolation.problems.length || tables.physical.length !== 0 !== isolation.polls) continue;
    const code = lower(`(function () {\n${prelude(readTables(tables, bundled.code))}${bundled.code}})();\n`) + stateLine(tables);
    const syntax = es5Violations(code);
    if (syntax.length) {
      report(`Device adapter ${label} does not lower to ES5: ${syntax.join(", ")}.`, entry.node);
      continue;
    }
    // A guest's events are those that its host's screen names.
    const events = tables.guest ? undefined : deviceEvents(entry.deviceType);
    const probe = await platform.probe(code, options.probeTimeoutMs ?? 1000, events && Object.keys(events), uses);
    if (probe) {
      const named = uses.find(use => probe.includes(`"${use.name}"`))?.node;
      report(`Device adapter ${label}: ${probe}`, named ?? entry.node);
      continue;
    }
    adapters.push({ className: entry.className, deviceType: entry.deviceType, code });
  }
  return { adapters, diagnostics };
}

/**
 * The console's `state` (docs/console.md): every number, Flag, container and LVar of the class's groups, read or not, as
 * a last line comment `//tet-state <name>:<index>:<kind> ...` that the engine drops and `JsGame` keeps for the console,
 * so that what an adapter reads stays all its JS memory holds.
 */
export function stateLine(tables: AdapterTables): string {
  const reads = (["local", "neighborhood", "global"] as const).flatMap(group => Object.entries(tables[group]))
    .filter(([, [, kind]]) => kind < 5).map(([name, [index, kind]]) => `${name}:${index}:${kind}`);
  return reads.length ? `//tet-state ${reads.join(" ")}\n` : "";
}

/**
 * Setup names for the build's render check, which has no setup (game-compiler.ts): for each list of setup names, the
 * names the code reads entries by, `.get("Rebels")`, then `<list>1`, `<list>2`... up to its greatest count, so that the
 * check renders, and measures, as many entries as a setup can give; as `JsGame::setup_names` takes them, a line each,
 * the list's setup key and its names separated by tabs.
 */
export function checkNames(code: string, keys: readonly SetupKey[]): string {
  const read = [...new Set([...code.matchAll(/\.get\("((?:[^"\\\n]|\\.)*)"\)/g)].map(match => JSON.parse(`"${match[1]}"`) as string))]
    .filter(name => !/[\t\n]/.test(name));
  return keys.filter(key => key.kind === "names").map(key => {
    const names = [...read];
    for (let at = 1; names.length < Math.max(key.max, 1); at++) names.push(`${key.name}${at}`);
    return [key.key, ...names.slice(0, Math.max(key.max, 1))].join("\t");
  }).join("\n");
}

function prelude(tables: AdapterTables): string {
  return `// Device adapter for class ${tables.className}; tables name only what it reads of this class and the game.\n` +
    `var __tetClass = ${JSON.stringify(tableText(tables))};\n`;
}

function formatMessage(message: Message): string {
  const at = message.location;
  return at ? `${at.file}:${at.line}:${at.column + 1}: ${message.text}` : message.text;
}

// mQuickJS runs device adapters synchronously: there is no job queue to settle a Promise.
export function synchronousOnly(path: string, contents: string): { text: string; location: { file: string; line: number; column: number } }[] {
  const kind = /\.[mc]?tsx?$/.test(path) ? ts.ScriptKind.TS : ts.ScriptKind.JS;
  const source = ts.createSourceFile(path, contents, ts.ScriptTarget.Latest, true, path.endsWith("x") ? ts.ScriptKind.TSX : kind);
  const errors: { text: string; location: { file: string; line: number; column: number } }[] = [];
  const report = (node: ts.Node, what: string): void => {
    const { line, character } = source.getLineAndCharacterOfPosition(node.getStart(source));
    errors.push({ text: `${what} is unsupported: mQuickJS runs device adapters synchronously.`, location: { file: path, line: line + 1, column: character } });
  };
  const visit = (node: ts.Node): void => {
    if (ts.isTypeNode(node) || ts.isInterfaceDeclaration(node) || ts.isTypeAliasDeclaration(node)) return;
    if (ts.canHaveModifiers(node) && ts.getModifiers(node)?.some(m => m.kind === ts.SyntaxKind.AsyncKeyword)) report(node, "An async function");
    if ((ts.isFunctionDeclaration(node) || ts.isFunctionExpression(node) || ts.isMethodDeclaration(node)) && node.asteriskToken) report(node, "A generator");
    if (ts.isAwaitExpression(node) || (ts.isForOfStatement(node) && node.awaitModifier)) report(node, "await");
    if (ts.isCallExpression(node) && node.expression.kind === ts.SyntaxKind.ImportKeyword) report(node, "Dynamic import()");
    if (ts.isIdentifier(node) && node.text === "Promise" &&
        !(ts.isPropertyAccessExpression(node.parent) && node.parent.name === node)) report(node, "Promise");
    ts.forEachChild(node, visit);
  };
  visit(source);
  return errors;
}

/**
 * ES5 for mQuickJS, as device adapters and JS callbacks run it, without comments or each line's indentation: the package
 * a device caches holds at most 64 KiB, and they were a third of a bundle. ES5 has no template literals, so no string
 * spans lines and stripping indentation changes no value, unless a string continues a line with a backslash, which would
 * lose the next line's indentation.
 */
export function lower(source: string): string {
  return ts.transpileModule(source, { compilerOptions: {
    target: ts.ScriptTarget.ES5, module: ts.ModuleKind.None, downlevelIteration: false, removeComments: true,
  } }).outputText.replace(/^[ \t]+/gm, "");
}

/** Syntax that ES5 lacks. Empty for code an ES5 parser accepts. */
export function es5Violations(code: string): string[] {
  const source = ts.createSourceFile("adapter.js", code, ts.ScriptTarget.Latest, true, ts.ScriptKind.JS);
  const found = new Set<string>();
  const visit = (node: ts.Node): void => {
    if (ts.isArrowFunction(node)) found.add("arrow function");
    if (ts.isClassLike(node)) found.add("class");
    if (ts.isTemplateExpression(node) || ts.isNoSubstitutionTemplateLiteral(node)) found.add("template literal");
    if (ts.isVariableDeclarationList(node) && node.flags & (ts.NodeFlags.Let | ts.NodeFlags.Const)) found.add("let/const");
    if (ts.isSpreadElement(node) || ts.isSpreadAssignment(node)) found.add("spread");
    if (ts.isShorthandPropertyAssignment(node)) found.add("shorthand property");
    if (ts.isComputedPropertyName(node)) found.add("computed property");
    if (ts.isObjectBindingPattern(node) || ts.isArrayBindingPattern(node)) found.add("destructuring");
    if (ts.isForOfStatement(node)) found.add("for-of");
    if (ts.isParameter(node) && node.initializer) found.add("default parameter");
    if ((ts.isFunctionLike(node) && "asteriskToken" in node && node.asteriskToken)) found.add("generator");
    if (ts.isAwaitExpression(node)) found.add("await");
    if (ts.isImportDeclaration(node) || ts.isExportDeclaration(node) || ts.isExportAssignment(node)) found.add("module syntax");
    ts.forEachChild(node, visit);
  };
  visit(source);
  return [...found];
}

/** The most keys a render's context has, and the longest string it starts with, in bytes. */
export const contextLimits = { keys: 32, stringBytes: 32 };

/** What kind a context value is: `number`, `boolean` or `string`. */
export type ContextKind = "number" | "boolean" | "string";

/**
 * A use of `ctx.<name>` in a device adapter's source; `kind` is what an assignment writes, if the build can tell.
 * `declared` is the context of the adapter object the use is written in, when that object declares one as an object
 * literal: a helper may build adapters for several device types, so a use is checked against its own object's
 * context, and against the one the bundle made only when the build cannot see that.
 */
export interface ContextUse {
  name: string;
  kind?: ContextKind;
  node?: ts.Node;
  declared?: ReadonlyMap<string, ContextKind | undefined>;
}

/**
 * The binding call a probe records for the context `renderer` was given: `context <json>`, which `probeVerdict` checks.
 * The object as the shim made it, so a getter or a nested value is seen as it is.
 */
export function contextCall(context: unknown): string {
  try {
    return "context " + JSON.stringify(context === undefined ? {} : context);
  } catch {
    return "context null";
  }
}

/**
 * What is wrong with the context a bundle declared (`contextCall`), and its uses (`ContextUse`), if anything: it must be
 * an object of at most `contextLimits.keys` numbers, booleans and short strings, and each use must name one of its keys
 * and write a value of its kind.
 */
export function contextProblem(json: string, uses: readonly ContextUse[] = []): string | undefined {
  let context: unknown;
  try { context = JSON.parse(json); } catch { return "its context is no plain object."; }
  if (typeof context !== "object" || context === null || Array.isArray(context)) {
    return "its context must be an object of numbers, booleans and strings.";
  }
  const entries = Object.entries(context as Record<string, unknown>);
  if (entries.length > contextLimits.keys) return `its context has ${entries.length} keys, at most ${contextLimits.keys}.`;
  const kinds = new Map<string, ContextKind>();
  for (const [key, value] of entries) {
    const kind = typeof value;
    if (kind !== "number" && kind !== "boolean" && kind !== "string") {
      return `context key "${key}" starts as ${value === null ? "null" : kind}: a context holds numbers, booleans and strings.`;
    }
    if (kind === "string" && new TextEncoder().encode(value as string).length > contextLimits.stringBytes) {
      return `context key "${key}" starts as a string over ${contextLimits.stringBytes} bytes.`;
    }
    kinds.set(key, kind);
  }
  for (const use of uses) {
    const known = use.declared ?? kinds;
    if (!known.has(use.name)) {
      return `the context has no key "${use.name}": ${known.size ? `it declares ${[...known.keys()].join(", ")}` : "it declares none"}.`;
    }
    const kind = known.get(use.name);
    if (use.kind && kind && use.kind !== kind) return `context key "${use.name}" is a ${kind}, but is given a ${use.kind}.`;
  }
}

/**
 * What a load probe concludes from the binding calls a bundle made while loading. Loading must register exactly
 * `adapter` (the event translation function) and `renderer` once each, and `poller` at most once, and call nothing
 * else: no game registration, reads or mutations happen while a device adapter loads. A call `on <name>` is a handler for
 * that hardware event, which must be one of `events`, if the device type's are known.
 */
export function probeVerdict(calls: readonly string[], events?: readonly string[], uses?: readonly ContextUse[]): string | undefined {
  if (calls.some(call => call.endsWith(" without a function"))) {
    return "defineAdapter must return on, an object of its hardware events, and a render function, and definePoll must be given a function.";
  }
  const context = calls.find(call => call.startsWith("context "));
  const problem = context === undefined ? undefined : contextProblem(context.slice("context ".length), uses);
  if (problem) return problem;
  calls = calls.filter(call => !call.startsWith("context "));
  const handled = calls.filter(call => call.startsWith("on ")).map(call => call.slice(3));
  const unknown = handled.find(name => events && !events.includes(name));
  if (unknown !== undefined) {
    return `this device type has no hardware event "${unknown}": it has ${events!.join(", ")}.`;
  }
  calls = calls.filter(call => !call.startsWith("on "));
  const expected = calls.includes("poller") ? ["adapter", "poller", "renderer"] : ["adapter", "renderer"];
  if ([...calls].sort().join() !== expected.join()) {
    return `loading must register \`adapter\` and \`renderer\` once each, \`poller\` at most once, and call nothing ` +
      `else; it called ${calls.length ? calls.join(", ") : "nothing"}.`;
  }
}

// `game.events.<name>` must name this class's event, with its recorded input count; the state's types name its values.
// A handler's parameters (`EventParameters`) must be those its hardware event has, if the device type's events are known.
// A poll's `hardware.read("<name>")` must name one of the device type's readings, if they are known.
function eventUses(
  program: ts.Program, files: ReadonlySet<string>, authoring: ReadonlySet<string>, tables: AdapterTables,
  events?: DeviceEventTable, uses: ContextUse[] = [], deviceType?: string, words?: ReadonlySet<string>,
  readings?: readonly string[],
): ts.Diagnostic[] {
  const checker = program.getTypeChecker();
  const result: ts.Diagnostic[] = [];
  const isPart = (node: ts.Node, part: string): boolean => {
    const symbol = checker.getTypeAtLocation(node).getSymbol() ?? checker.getTypeAtLocation(node).aliasSymbol;
    return symbol?.getName() === part &&
      !!symbol.declarations?.some(declaration => authoring.has(resolve(declaration.getSourceFile().fileName)));
  };
  const check = (access: ts.Node, name: string): void => {
    const entry = tables.events[name];
    if (!entry) {
      result.push(adapterDiagnostic(`Class "${tables.className}" has no event "${name}".`, access));
      return;
    }
    const call = access.parent;
    if (ts.isCallExpression(call) && call.expression === access && !call.arguments.some(ts.isSpreadElement) &&
        call.arguments.length !== entry[1]) {
      result.push(adapterDiagnostic(`Event "${name}" of class "${tables.className}" takes ${entry[1]} recorded inputs.`, call));
    }
  };
  // The hardware event whose handler `node` is in: the name of the `on` member that holds the function around it.
  const handlerOf = (node: ts.Node): string | undefined => {
    for (let at: ts.Node | undefined = node; at; at = at.parent) {
      if (!ts.isFunctionLike(at)) continue;
      const member = ts.isMethodDeclaration(at) ? at : at.parent;
      if ((ts.isPropertyAssignment(member) || ts.isMethodDeclaration(member)) && !ts.isComputedPropertyName(member.name)) {
        return member.name.text;
      }
    }
  };
  const checkParameter = (access: ts.Node, name: string): void => {
    const event = handlerOf(access);
    const parameters = event === undefined ? undefined : events?.[event];
    if (!parameters || name in parameters) return;
    const has = Object.keys(parameters);
    result.push(adapterDiagnostic(`Hardware event "${event}" has no parameter "${name}": ` +
      `${has.length ? `it has ${has.join(", ")}` : "it has none"}.`, access));
  };
  // What an assignment to `ctx.<name>` writes, if its type is one kind.
  const kindOf = (node: ts.Node): ContextKind | undefined => {
    const type = checker.getTypeAtLocation(node);
    if (type.flags & ts.TypeFlags.Any) return undefined;
    if (type.flags & ts.TypeFlags.NumberLike) return "number";
    if (type.flags & ts.TypeFlags.BooleanLike) return "boolean";
    if (type.flags & ts.TypeFlags.StringLike) return "string";
  };
  const written = (access: ts.Node): ContextKind | undefined => {
    const parent = access.parent;
    if (ts.isBinaryExpression(parent) && parent.left === access) {
      const operator = parent.operatorToken.kind;
      if (operator === ts.SyntaxKind.EqualsToken) return kindOf(parent.right);
      if (operator === ts.SyntaxKind.PlusEqualsToken) return kindOf(parent.right) === "string" ? "string" : undefined;
      if (operator >= ts.SyntaxKind.FirstCompoundAssignment && operator <= ts.SyntaxKind.LastCompoundAssignment) return "number";
    }
    if ((ts.isPrefixUnaryExpression(parent) || ts.isPostfixUnaryExpression(parent)) &&
        (parent.operator === ts.SyntaxKind.PlusPlusToken || parent.operator === ts.SyntaxKind.MinusMinusToken)) return "number";
  };
  // An adapter that names a device type or family serves that one: its API is that type's (`RenderApi`).
  const checkType = (call: ts.CallExpression): void => {
    const named = call.typeArguments?.[1];
    if (!deviceType || !named || !ts.isLiteralTypeNode(named) || !ts.isStringLiteral(named.literal)) return;
    const type = named.literal.text;
    if (type !== deviceType && !familyMembers(type).includes(deviceType)) {
      result.push(adapterDiagnostic(`This device adapter names device type "${type}", but serves "${deviceType}".`, named));
    }
  };
  // The context the adapter object around `node` declares as an object literal, if one does.
  const declaredAround = (node: ts.Node): Map<string, ContextKind | undefined> | undefined => {
    for (let at: ts.Node | undefined = node.parent; at; at = at.parent) {
      if (!ts.isObjectLiteralExpression(at)) continue;
      const context = at.properties.find(property => ts.isPropertyAssignment(property) && property.name.getText() === "context");
      if (!context || !ts.isPropertyAssignment(context)) continue;
      if (!ts.isObjectLiteralExpression(context.initializer)) return undefined;
      const declared = new Map<string, ContextKind | undefined>();
      for (const property of context.initializer.properties) {
        if (!ts.isPropertyAssignment(property)) return undefined;
        declared.set(property.name.getText().replace(/^["']|["']$/g, ""), kindOf(property.initializer));
      }
      return declared;
    }
  };
  // A literal coordinate off the board: `api.leds.set(12, …)`. One the render computes is the simulator's warning.
  const checkBoard = (call: ts.CallExpression): void => {
    const method = call.expression;
    if (!ts.isPropertyAccessExpression(method) || !ts.isPropertyAccessExpression(method.expression)) return;
    const group = method.expression;
    const called = `${group.name.text}.${method.name.text}`;
    const board = boardCoordinates.find(board => called in board.calls && isPart(group.expression, board.api));
    const size = board?.calls[called];
    if (!size) return;
    // A rectangle is cut to the panel's edges: only one that starts past them is off it.
    const cut = called === "panel.rect";
    for (const [index, argument] of call.arguments.slice(0, size.length).entries()) {
      const value = literalNumber(argument);
      if (value !== undefined && (cut ? value >= size[index] : !(Number.isInteger(value) && value >= 0 && value < size[index]))) {
        result.push(adapterDiagnostic(cut ? `${called}: ${value} starts past the board's edge, ${size[index] - 1}.`
          : `${called}: ${value} is off the board, whose places are the whole numbers 0 to ${size[index] - 1}.`, argument));
      }
    }
  };
  // The parts of `game` whose names the build lists only as the adapter's code writes them out (`readTables`).
  const listed = ["AdapterEvents", "AdapterState", "AdapterValues", "AdapterShared", "AdapterParamValues", "AdapterKeyed",
    "AdapterEntry"];
  const isListed = (node: ts.Node): boolean => {
    const type = checker.getTypeAtLocation(node);
    // `global` is the class's and the game's: an intersection.
    return [type, ...type.isIntersection() ? type.types : []].flatMap(part => [part.aliasSymbol, part.getSymbol()])
      .some(symbol => !!symbol && listed.includes(symbol.getName()) &&
        !!symbol.declarations?.some(declaration => authoring.has(resolve(declaration.getSourceFile().fileName))));
  };
  // A name computed at run time: refused unless each name it can be is a string the code writes out.
  const checkComputed = (key: ts.Expression, at: ts.Node): void => {
    if (!words || ts.isStringLiteralLike(key)) return;
    const type = checker.getTypeAtLocation(key);
    const names = (type.isUnion() ? type.types : [type]).map(item => item.isStringLiteral() ? item.value : undefined);
    if (names.every(name => name !== undefined && words.has(name))) return;
    result.push(adapterDiagnostic("A device adapter reads the game's state, params, events and timers only by names its " +
      "code writes out: the build lists only those. Write the name out, game.state.local.<name>, or read an entry with get().", at));
  };
  // A reading the board does not have stops the poll on it, where the simulator reads it as 0 (docs/screens.md#readings).
  const checkReading = (call: ts.CallExpression): void => {
    const method = call.expression;
    const name = call.arguments[0];
    if (!readings || !name || !ts.isPropertyAccessExpression(method) || method.name.text !== "read" ||
        !isPart(method.expression, "HardwareReadings")) return;
    const type = checker.getTypeAtLocation(name);
    for (const item of type.isUnion() ? type.types : [type]) {
      if (!item.isStringLiteral() || readings.includes(item.value)) continue;
      result.push(adapterDiagnostic(`A device of type "${deviceType}" has no reading "${item.value}": it has ` +
        `${readings.length ? readings.join(", ") : "none"}.`, name));
    }
  };
  const visit = (node: ts.Node): void => {
    if (ts.isCallExpression(node) && ts.isIdentifier(node.expression) && node.expression.text === "defineAdapter") checkType(node);
    if (ts.isCallExpression(node)) checkReading(node);
    if (ts.isCallExpression(node)) checkBoard(node);
    if (ts.isElementAccessExpression(node) && isListed(node.expression)) checkComputed(node.argumentExpression, node);
    if (ts.isBindingElement(node) && node.propertyName && ts.isComputedPropertyName(node.propertyName) && isListed(node.parent)) {
      checkComputed(node.propertyName.expression, node);
    }
    if (ts.isCallExpression(node) && ts.isPropertyAccessExpression(node.expression) && node.expression.name.text === "scheduled" &&
        isPart(node.expression.expression, "AdapterGame") && node.arguments[0]) {
      checkComputed(node.arguments[0], node);
    }
    const [from, name] = ts.isPropertyAccessExpression(node) ? [node.expression, node.name.text]
      : ts.isElementAccessExpression(node) && ts.isStringLiteralLike(node.argumentExpression) ? [node.expression, node.argumentExpression.text]
      : ts.isBindingElement(node) ? [node.parent, (node.propertyName ?? node.name).getText()] : [];
    if (from && name !== undefined) {
      if (!ts.isBindingElement(node) && isPart(from, "AdapterEvents")) check(node, name);
      if (events && isPart(from, "EventParameters")) checkParameter(node, name);
      if (!ts.isBindingElement(node) && isPart(from, "AdapterContext")) uses.push({ name, kind: written(node), node, declared: declaredAround(node) });
    }
    ts.forEachChild(node, visit);
  };
  for (const source of program.getSourceFiles()) {
    if (files.has(resolve(source.fileName))) visit(source);
  }
  return result;
}

/**
 * The boards' calls that take a coordinate or an index, by the API that has them: each coordinate's size. A board ignores
 * a call off it; the build refuses one it can tell, a literal (docs/screens.md#what-a-device-can-do). Unknown buttons and
 * sounds are its types' (`RgBoxButton`, `BoardSound`).
 */
const boardCoordinates: readonly { api: string; calls: Readonly<Record<string, readonly number[]>> }[] = [
  { api: "SemaphoreApi", calls: { "leds.set": [12] } },
  { api: "LogicApi", calls: { "display.set": [10, 10], "status.set": [5] } },
  { api: "RoboDeckApi", calls: { "panel.set": [64, 64], "panel.rect": [64, 64] } },
];

/** The number `node` spells, as `3` or `-1`; undefined for anything else. */
function literalNumber(node: ts.Expression): number | undefined {
  if (ts.isNumericLiteral(node)) return Number(node.text);
  if (ts.isPrefixUnaryExpression(node) && node.operator === ts.SyntaxKind.MinusToken && ts.isNumericLiteral(node.operand)) {
    return -Number(node.operand.text);
  }
}

function adapterDiagnostic(message: string, node?: ts.Node): ts.Diagnostic {
  return {
    file: node?.getSourceFile(), start: node?.getStart(), length: node?.getWidth(),
    code: adapterDiagnosticCode, source: "GAME", category: ts.DiagnosticCategory.Error, messageText: message,
  };
}

/**
 * Poll isolation: a bundle's poll function may share no mutable module variable with its device
 * adapter's `on` and `render`, which see the game, so no game state reaches the poll function. Works on esbuild's
 * bundle, where every module's top-level declarations share one scope: the module variables a function reaches are those
 * it names, and those the module functions it names reach in turn. A module variable is mutable unless it is a function
 * or initialised with a primitive literal and never assigned again (esbuild turns top-level `const` into `var`, so
 * `const` cannot tell). `definePoll` must be called at the top level, once, so that its function closes over no local
 * of another function. Returns whether the bundle registers a poll function, and what is wrong.
 */
export function pollIsolation(code: string): { polls: boolean; problems: string[] } {
  const fileName = "/adapter-bundle.js";
  const source = ts.createSourceFile(fileName, code, ts.ScriptTarget.Latest, true, ts.ScriptKind.JS);
  // A host of this one file, not ts.createCompilerHost, which needs ts.sys (absent in a browser).
  const host: ts.CompilerHost = {
    getSourceFile: name => name === fileName ? source : undefined, fileExists: name => name === fileName,
    readFile: name => name === fileName ? code : undefined, writeFile: () => {}, getDefaultLibFileName: () => "lib.d.ts",
    getCurrentDirectory: () => "/", getCanonicalFileName: name => name, useCaseSensitiveFileNames: () => true,
    getNewLine: () => "\n",
  };
  const program = ts.createProgram([fileName], { allowJs: true, noEmit: true, noLib: true, types: [] }, host);
  const checker = program.getTypeChecker();

  // esbuild's iife: `"use strict"; (() => { ...modules... })();`; its body is the shared module scope.
  const wrapper = source.statements.filter(ts.isExpressionStatement).map(item => item.expression).find(ts.isCallExpression);
  const callee = wrapper && ts.isCallExpression(wrapper) ? ts.skipPartiallyEmittedExpressions(wrapper.expression) : undefined;
  const inner = callee && ts.isParenthesizedExpression(callee) ? callee.expression : undefined;
  const statements = inner && (ts.isArrowFunction(inner) || ts.isFunctionExpression(inner)) && ts.isBlock(inner.body)
    ? inner.body.statements : source.statements;
  const moduleLevel = new Set<ts.Node>();
  for (const statement of statements) {
    if (ts.isFunctionDeclaration(statement)) moduleLevel.add(statement);
    if (ts.isVariableStatement(statement)) for (const item of statement.declarationList.declarations) moduleLevel.add(item);
  }
  const declarationOf = (node: ts.Identifier): ts.Node | undefined => {
    const declaration = checker.getSymbolAtLocation(node)?.declarations?.[0];
    return declaration && moduleLevel.has(declaration) ? declaration : undefined;
  };
  const functionOf = (declaration: ts.Node | undefined): ts.FunctionLikeDeclaration | undefined => {
    if (declaration && ts.isFunctionDeclaration(declaration)) return declaration;
    const init = declaration && ts.isVariableDeclaration(declaration) ? declaration.initializer : undefined;
    return init && (ts.isArrowFunction(init) || ts.isFunctionExpression(init)) ? init : undefined;
  };
  // A registration of the shim: `definePoll` hands its function to `__tet.poller`, `defineAdapter` to `__tet.adapter`.
  const registers = (declaration: ts.Node | undefined, name: string): boolean => {
    const fn = functionOf(declaration);
    let found = false;
    const visit = (node: ts.Node): void => {
      if (ts.isPropertyAccessExpression(node) && node.name.text === name) found = true;
      ts.forEachChild(node, visit);
    };
    if (fn?.body) visit(fn.body);
    return found;
  };
  const assigned = new Set<ts.Node>();
  const calls: { kind: "poll" | "adapter"; call: ts.CallExpression }[] = [];
  const scan = (node: ts.Node): void => {
    const target = ts.isBinaryExpression(node) && node.operatorToken.kind >= ts.SyntaxKind.FirstAssignment &&
      node.operatorToken.kind <= ts.SyntaxKind.LastAssignment ? node.left
      : (ts.isPrefixUnaryExpression(node) || ts.isPostfixUnaryExpression(node)) &&
        (node.operator === ts.SyntaxKind.PlusPlusToken || node.operator === ts.SyntaxKind.MinusMinusToken) ? node.operand
      : undefined;
    const declaration = target && ts.isIdentifier(target) ? declarationOf(target) : undefined;
    if (declaration) assigned.add(declaration);
    if (ts.isCallExpression(node) && ts.isIdentifier(node.expression)) {
      const declaration = declarationOf(node.expression);
      if (registers(declaration, "poller")) calls.push({ kind: "poll", call: node });
      else if (registers(declaration, "adapter")) calls.push({ kind: "adapter", call: node });
    }
    ts.forEachChild(node, scan);
  };
  scan(source);

  const mutable = (declaration: ts.Node): boolean => {
    if (functionOf(declaration)) return assigned.has(declaration);
    if (!ts.isVariableDeclaration(declaration)) return false;
    let init = declaration.initializer;
    while (init && ts.isParenthesizedExpression(init)) init = init.expression;
    const primitive = !init || ts.isNumericLiteral(init) || ts.isStringLiteral(init) || ts.isNoSubstitutionTemplateLiteral(init) ||
      init.kind === ts.SyntaxKind.TrueKeyword || init.kind === ts.SyntaxKind.FalseKeyword || init.kind === ts.SyntaxKind.NullKeyword ||
      (ts.isPrefixUnaryExpression(init) && ts.isNumericLiteral(init.operand));
    return !primitive || assigned.has(declaration);
  };
  /** Module variables `root` reaches: named in it, or reached by a module function it names. */
  const reach = (root: ts.Node): Map<ts.Node, string> => {
    const found = new Map<ts.Node, string>();
    const pending: ts.Node[] = [root];
    while (pending.length) {
      const visit = (node: ts.Node): void => {
        const declaration = ts.isIdentifier(node) ? declarationOf(node) : undefined;
        if (declaration && !found.has(declaration)) {
          found.set(declaration, (node as ts.Identifier).text);
          const fn = functionOf(declaration);
          if (fn) pending.push(fn);
        }
        ts.forEachChild(node, visit);
      };
      visit(pending.pop()!);
    }
    return found;
  };
  const argument = (call: ts.CallExpression): ts.Node | undefined => {
    const first = call.arguments[0];
    return first && ts.isIdentifier(first) ? functionOf(declarationOf(first)) ?? first : first;
  };

  const problems: string[] = [];
  const polls = calls.filter(item => item.kind === "poll");
  if (polls.length > 1) problems.push("definePoll is called more than once; a device adapter has one poll function.");
  for (const { call } of polls) {
    if (!ts.isExpressionStatement(call.parent) || !statements.includes(call.parent)) {
      problems.push("call definePoll at the top level of the device adapter's module, not inside a function.");
    }
  }
  const poll = polls[0] && argument(polls[0].call);
  if (poll && !problems.length) {
    const polled = reach(poll);
    const shared = new Set<string>();
    for (const { call } of calls.filter(item => item.kind === "adapter")) {
      const adapter = argument(call);
      if (!adapter) continue;
      for (const [declaration, name] of reach(adapter)) {
        if (polled.has(declaration) && mutable(declaration)) shared.add(name);
      }
    }
    if (shared.size) {
      problems.push(`the poll function shares mutable module variables with on or render: ${[...shared].sort().join(", ")}. ` +
        "It may see only the hardware, never game state.");
    }
  }
  return { polls: polls.length > 0, problems };
}
