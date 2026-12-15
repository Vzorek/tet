import type { BuildDiagnostic } from "./diagnostics";

/** Scenario JSON shared by persistent authoring and simulator replay. */
export interface ScenarioDevice {
  [key: string]: unknown;
  name?: string;
  className?: string;
  x?: number;
  y?: number;
  values?: Record<string, number>;
  identifier?: string;
  /** False: a player who carries no device, only cards. */
  device?: boolean;
  cards?: ScenarioCard[];
}
export interface ScenarioAction {
  [key: string]: unknown;
  type: string;
  time: number;
  device?: number;
  name?: string;
  x?: number;
  y?: number;
}
/** An NFC card (docs/cards.md): loose, in `Scenario.cards`, or carried, in a device's `cards`. */
export interface ScenarioCard {
  [key: string]: unknown;
  name?: string;
  model?: "NTAG213" | "NTAG215" | "NTAG216";
  colour?: number;
  marking?: number;
  className?: string;
  values?: Record<string, number>;
}
export interface Scenario {
  [key: string]: unknown;
  devices: ScenarioDevice[];
  duration: number;
  actions?: ScenarioAction[];
  cards?: ScenarioCard[];
}
function object(v: unknown): v is Record<string, any> {
  return !!v && typeof v === "object" && !Array.isArray(v);
}
function number(
  v: unknown,
  min: number,
  max: number,
  name: string,
  integer = false,
) {
  if (
    typeof v !== "number" ||
    !Number.isFinite(v) ||
    v < min ||
    v > max ||
    (integer && !Number.isInteger(v))
  )
    throw new Error(
      `${name} must be ${integer ? "an integer " : ""}between ${min} and ${max}`,
    );
}
function optional(
  v: any,
  key: string,
  min: number,
  max: number,
  integer = false,
) {
  if (v[key] != null) number(v[key], min, max, key, integer);
}
function values(v: unknown) {
  if (v == null) return;
  if (!object(v) || Object.keys(v).length > 64)
    throw new Error("Setup values must be an object of at most 64 keys");
  Object.entries(v).forEach(([key, n]) =>
    number(n, 0, 4294967295, `Setup ${key}`, true),
  );
}
/** The names of a scenario's cards, in the engine's order: the loose ones, then each device's. */
export function scenarioCards(s: any): string[] {
  const all = [
    ...(s.cards ?? []),
    ...(s.devices ?? []).flatMap((d: any) => d?.cards ?? []),
  ];
  return all.map((c: any, i: number) => c?.name ?? `Card ${i + 1}`);
}
function validateCards(list: unknown) {
  if (list == null) return;
  if (!Array.isArray(list)) throw new Error("cards must be an array");
  for (const c of list) {
    if (!object(c)) throw new Error("A card must be an object");
    for (const key of ["name", "className"])
      if (c[key] != null && typeof c[key] !== "string")
        throw new Error(`A card's ${key} must be text`);
    if (c.model != null && !["NTAG213", "NTAG215", "NTAG216"].includes(c.model))
      throw new Error("A card's model is NTAG213, NTAG215 or NTAG216");
    optional(c, "colour", 0, 255, true);
    optional(c, "marking", 0, 65535, true);
    values(c.values);
    if (c.values != null && !c.className)
      throw new Error("A card with values needs a className");
  }
}
/**
 * A command action as the engine takes it (`Engine::command`): `start`, or `start +<in>` scheduled `in` seconds of the
 * session clock later, `cancel <entry>` of a scheduled entry by its number in the timeline, `next`, the schedule's
 * next prepared step now, or `end <entry>` of a lasting timeline event: now, to `length` seconds from its start, or
 * `extend` seconds later (docs/tet.md, docs/sessions.md#lasting-events).
 */
export function commandLine(a: { name: string; in?: number; entry?: number; length?: number; extend?: number }): string {
  if (a.name === "cancel") return `cancel ${(a.entry ?? 0).toString(16)}`;
  if (a.name === "end") {
    const change = a.length != null ? ` ${a.length}` : a.extend != null ? ` +${a.extend}` : "";
    return `end ${(a.entry ?? 0).toString(16)}${change}`;
  }
  return a.in != null ? `${a.name} +${a.in}` : a.name;
}
export function validateAction(
  a: any,
  count: number,
  cards: readonly string[] = [],
): void {
  if (!object(a)) throw new Error("Action must be an object");
  const card = () => {
    if (!cards.includes(a.card))
      throw new Error(`There is no card called ${JSON.stringify(a.card)}`);
  };
  if (a.type === "present") {
    number(a.device, 0, count - 1, "Action device", true);
    card();
    if (a.input != null && (typeof a.input !== "string" || a.input.length > 128))
      throw new Error("Invalid input name");
  } else if (a.type === "withdraw") card();
  else if (a.type === "command") {
    if (!["create", "start", "pause", "cancel", "next", "end"].includes(a.name))
      throw new Error("Unknown game command");
    if (a.in != null) {
      if (a.name !== "start" && a.name !== "pause")
        throw new Error("Only a start or pause is scheduled with in");
      number(a.in, 1, 0xffffffff, "Command in (seconds)", true);
    }
    if (a.name === "cancel") number(a.entry, 0, 0xffff, "Cancelled entry", true);
    else if (a.name === "end") number(a.entry, 0, 0xffff, "Ended entry", true);
    else if (a.entry != null) throw new Error("Only cancel and end name an entry");
    if (a.length != null || a.extend != null) {
      if (a.name !== "end" || (a.length != null && a.extend != null))
        throw new Error("Only an end gives a length or an extension, one of them");
      number(a.length ?? a.extend, 0, 4294967, "End length (seconds)", true);
    }
  } else if (a.type === "input" || a.type === "move") {
    number(a.device, 0, count - 1, "Action device", true);
    if (
      a.type === "input" &&
      (typeof a.name !== "string" || a.name.length > 128)
    )
      throw new Error("Invalid input name");
    if (a.type === "move") {
      number(a.x, -1000000, 1000000, "Move x");
      number(a.y, -1000000, 1000000, "Move y");
    }
  } else throw new Error("Unknown action");
}
export function validateScenario(value: unknown): Scenario {
  if (!object(value)) throw new Error("Scenario must be an object");
  const s = value;
  if (
    !Array.isArray(s.devices) ||
    s.devices.length < 1 ||
    s.devices.length > 32
  )
    throw new Error("Scenario requires 1–32 devices");
  number(s.duration, 1, 86400000, "Duration", true);
  optional(s, "seed", 0, 4294967295, true);
  optional(s, "range", Number.MIN_VALUE, 1000000);
  optional(s, "pollMs", 10, 1000, true);
  optional(s, "deliveryDelayMs", 0, 1000, true);
  if (s.loss != null && s.loss !== 0)
    throw new Error("Radio loss is unsupported; use range and movement");
  const macs = new Set<string>();
  s.devices.forEach((d: any, i: number) => {
    if (!object(d)) throw new Error("Device must be an object");
    for (const key of ["name", "className", "deviceType"])
      if (d[key] != null && typeof d[key] !== "string")
        throw new Error(`${key} must be text`);
    optional(d, "x", -1000000, 1000000);
    optional(d, "y", -1000000, 1000000);
    // Seconds after the game first starts (docs/tutorial.md#scenariojson).
    optional(d, "joinsAt", 0, 86400);
    optional(d, "leavesAt", 0, 86400);
    if (d.on != null)
      throw new Error("on is not a scenario field: a device that comes late has joinsAt");
    let mac = (0x020000000000 + i).toString(16);
    if (d.mac != null) {
      if (
        typeof d.mac !== "string" ||
        !/^[0-9a-f]{12}$/i.test(d.mac.replace(/[:-]/g, ""))
      )
        throw new Error("MAC must contain twelve hex digits");
      const n = parseInt(d.mac.replace(/[:-]/g, ""), 16);
      if (n) mac = n.toString(16);
    }
    if (macs.has(mac)) throw new Error("Device MACs must be unique");
    macs.add(mac);
    values(d.values);
    if (
      d.identifier != null &&
      (typeof d.identifier !== "string" || !/^[-\w]{1,12}$/.test(d.identifier))
    )
      throw new Error("An identifier is 1 to 12 letters, digits, '-' or '_'");
    if (d.device != null && typeof d.device !== "boolean")
      throw new Error("device must be true or false");
    validateCards(d.cards);
  });
  optional(s, "tickMs", 10, 3600000, true);
  validateCards(s.cards);
  const cards = scenarioCards(s);
  if (cards.length > 32) throw new Error("Scenario supports at most 32 cards");
  if (new Set(cards).size !== cards.length)
    throw new Error("Two cards have the same name");
  const actions = s.actions ?? [];
  if (!Array.isArray(actions) || actions.length > 2048)
    throw new Error("Scenario supports at most 2048 actions");
  for (const a of actions) {
    validateAction(a, s.devices.length, cards);
    number(a.time, 0, s.duration, "Action time", true);
  }
  return structuredClone(s) as Scenario;
}
export function removeScenarioDevice(s: Scenario, index: number): Scenario {
  if (!Number.isInteger(index) || index <= 0 || index >= s.devices.length)
    throw new Error("The root cannot be removed");
  const next = structuredClone(s);
  next.devices.splice(index, 1);
  next.actions = (next.actions ?? [])
    .filter((a) => a.type === "command" || a.device !== index)
    .map((a) =>
      a.type !== "command" && a.device! > index
        ? { ...a, device: a.device! - 1 }
        : a,
    );
  return validateScenario(next);
}

/** What in scenario.json does not fit its game: `values` are those of each class. */
export function scenarioMistakes(
  text: string,
  values: ReadonlyMap<string, readonly string[]>,
): BuildDiagnostic[] {
  let scenario: Scenario;
  try {
    scenario = validateScenario(JSON.parse(text));
  } catch (e) {
    const message = e instanceof Error ? e.message : String(e);
    // Where JSON.parse says it is: V8 in brackets, with the position before; others as "at line 6 column 3 of".
    const at = e instanceof SyntaxError ? /line (\d+) column (\d+)/.exec(message) : null;
    const position = e instanceof SyntaxError && !at ? /position (\d+)/.exec(message) : null;
    const before = position ? text.slice(0, Number(position[1])).split("\n") : null;
    return [{ file: "scenario.json", line: at ? Number(at[1]) : (before?.length ?? 1), column: at ? Number(at[2]) : before ? before.at(-1)!.length + 1 : 1,
      length: 1, severity: "error", code: "",
      message: e instanceof SyntaxError ? `This is not JSON: ${message.replace(/ in JSON at position.*| at line \d+ column.*/s, "")}. Is a comma or a bracket missing, or one too many, here or just before?` : message }];
  }
  const { devices } = scenario,
    out: BuildDiagnostic[] = [],
    names = new Set<string>();
  const list = (all: Iterable<string>) => [...all].join(", ") || "none";
  let from = 0;
  for (const { name, className, values: own } of devices) {
    // Where the device stands in the text, by its name, which follows those before it.
    const named = name ? text.indexOf(JSON.stringify(name), from) : -1;
    if (named >= 0) from = named + 1;
    const mistake = (word: string, message: string) => {
      const found = text.indexOf(JSON.stringify(word), Math.max(0, from - 1)),
        before = text.slice(0, Math.max(0, found)).split("\n");
      out.push({
        file: "scenario.json",
        line: before.length,
        column: before.at(-1)!.length + 1,
        length: JSON.stringify(word).length,
        severity: "error",
        code: "",
        message,
      });
    };
    if (name && names.has(name))
      mistake(name, `Two devices are called "${name}"; give each its own name.`);
    if (name) names.add(name);
    if (className && !values.has(className))
      mistake(
        className,
        `The game has no class "${className}"; it has ${list(values.keys())}.`,
      );
    else if (className)
      for (const key of Object.keys(own ?? {}))
        if (!values.get(className)!.includes(key))
          mistake(
            key,
            `The class "${className}" has no value "${key}"; it has ${list(values.get(className)!)}.`,
          );
  }
  return out;
}

/** Per class of a build's metadata, the names of the setup keys that its rows give: its own, not the game-wide ones. */
export function keysOfRows(metadata: any): Map<string, string[]> {
  const keys: { key: number; name: string; source?: string }[] = metadata?.keys ?? [];
  return new Map(
    (metadata?.classes ?? []).map((c: { name: string; requiredKeys?: number[] }) => [
      c.name,
      (c.requiredKeys ?? []).flatMap((code) => keys.filter((key) => key.key === code && key.source !== "game").map((key) => key.name)),
    ]),
  );
}
