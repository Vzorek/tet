import type { BuildDiagnostic } from "./diagnostics";

/** Scenario JSON shared by persistent authoring and simulator replay. */
export interface ScenarioDevice {
  [key: string]: unknown;
  name?: string;
  className?: string;
  x?: number;
  y?: number;
  values?: Record<string, number>;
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
export interface Scenario {
  [key: string]: unknown;
  devices: ScenarioDevice[];
  duration: number;
  actions?: ScenarioAction[];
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
export function validateAction(a: any, count: number): void {
  if (!object(a)) throw new Error("Action must be an object");
  if (a.type === "command") {
    if (!["create", "start", "pause"].includes(a.name))
      throw new Error("Unknown game command");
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
    if (d.values != null) {
      if (!object(d.values) || Object.keys(d.values).length > 64)
        throw new Error("Setup values must be an object of at most 64 keys");
      Object.entries(d.values).forEach(([key, v]) =>
        number(v, 0, 4294967295, `Setup ${key}`, true),
      );
    }
  });
  const actions = s.actions ?? [];
  if (!Array.isArray(actions) || actions.length > 2048)
    throw new Error("Scenario supports at most 2048 actions");
  for (const a of actions) {
    validateAction(a, s.devices.length);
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
  const { devices } = validateScenario(JSON.parse(text)),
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
