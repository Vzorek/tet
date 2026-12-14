import type { CardLayout } from "./card-layout.js";
import { formatVersion } from "./format.js";
import type { AdvertisedValue } from "./neighborhood.js";
import type { DistanceThreshold, EnvironmentInitializer, ScheduleStep, SetupKey } from "./game-model.js";
import { compareUtf8, fnv1a32 } from "./setup-keys.js";

/** What a package sets for one device type. */
export type DeviceTypeSettings = DistanceThreshold & { neighborhoodBytes: number; transactionBytes: number };

/** The cache's largest object (`Library::max_object_size`). */
export const maxPackageSize = 64 * 1024;
/** How long after its event a merge marked "auto" applies by itself, unless the package says otherwise. */
export const defaultAutoMergeAfter = 120_000;

/**
 * Index capacities of a package, as C++ `PackageIndex` and `Setup::max_values` decode them: a device reserves room
 * for the whole index, so the build refuses a package that a device would reject.
 */
export const packageLimits = {
  keys: 64,
  labels: 128, // Across all keys.
  environment: 64,
  classes: 32,
  adapters: 64,
  valuesPerSetupEntry: 64, // A class's required keys become one setup entry's values.
} as const;

/** Every capacity a package exceeds, as build messages. */
export function capacityProblems(game: RuntimePackage): string[] {
  const problems: string[] = [];
  const over = (count: number, limit: number, what: string) => {
    if (count > limit) problems.push(`Package has ${count} ${what}; a device accepts at most ${limit}`);
  };
  over(game.keys.length, packageLimits.keys, "setup keys");
  over(game.keys.reduce((sum, key) => sum + key.labels.length, 0), packageLimits.labels, "setup labels in all");
  over(game.environment.length, packageLimits.environment, "environment fields");
  over(game.classes.length, packageLimits.classes, "device classes");
  over(game.adapters.length, packageLimits.adapters, "device adapters");
  for (const device of game.classes) {
    over(device.requiredKeys.length, packageLimits.valuesPerSetupEntry, `setup keys required by class ${device.name}`);
  }
  return problems;
}

/**
 * A TET package. Logic is stored once per class; device adapters once per
 * (class, device type). Setup metadata lets a root validate rows without running JS.
 */
export interface RuntimePackage {
  name: string;
  revision: number;
  /** Whether the full root may reconcile local state; absent means "pausedCorrectionsOnly" (docs/rules.md). */
  corrections?: "pausedCorrectionsOnly" | "liveCorrections";
  /** What a device that hears a pause late does; absent means "now" (docs/sessions.md#late-entries). */
  latePause?: "now" | "atItsTimeIfAlone" | "atItsTime";
  /** The timeline event types, by code, that a device does not take "now" when it hears them late. */
  lateEvents?: readonly { type: number; late: "now" | "atItsTimeIfAlone" | "atItsTime" }[];
  requiredRoot: "partial" | "full";
  /** How many hours a session is expected to last, 1 to 255; absent means 8 (definePackage's `expectedHours`). */
  expectedHours?: number;
  /** How long after its event a merge marked "auto" applies by itself, in ms (definePackage's `autoMergeAfter`). */
  autoMergeAfter?: number;
  /** The game's schedule (definePackage's `schedule`; docs/rules.md#schedule). */
  schedule?: readonly ScheduleStep[];
  keys: readonly SetupKey[];
  environment: readonly EnvironmentInitializer[];
  classes: readonly {
    name: string;
    /** The game itself, which the root plays. */
    root: boolean;
    ownerScoped: boolean;
    /** Stable keys, each present in `keys`. */
    requiredKeys: readonly number[];
    logic: string;
    /** Set for a guest class: its card layout (class flag b2). */
    guest?: CardLayout;
    /** Set when another class hears this one: its advertisement period and advertised values (class flag b3). */
    advertise?: { periodMs: number; values: readonly AdvertisedValue[] };
    /** The classes this one hears, by class index, ascending, with their leave times (class flag b4). */
    listens?: readonly { classIndex: number; leaveMs: number }[];
    /** Set when the class responds to transactions: the mask of its initiator classes' indexes (class flag b5). */
    responds?: number;
    /** Set for a host class: the index of the guest class it gives a card no setup row names (class flag b6). */
    provisions?: number;
  }[];
  adapters: readonly { className: string; deviceType: string; code: string }[];
  /**
   * Distance thresholds and table budgets per device type, sorted by device type bytes; others use the runtime's
   * defaults.
   */
  deviceTypes?: readonly DeviceTypeSettings[];
  /**
   * Every global and environment value, by code, with its width: publications carry a class's global values, and a
   * history's environment components, as one block in this order (docs/radio.md).
   */
  published?: readonly { code: number; width: number }[];
  /** The invariant bundle a full root runs over its views of every device (docs/rules.md). */
  invariants?: string;
}

class Writer {
  readonly chunks: Uint8Array[] = [];

  signed(value: number, label: string): void {
    if (!Number.isInteger(value) || value < -128 || value > 127) throw Error(`Package ${label} ${value} does not fit in 8 bits`);
    this.chunks.push(Uint8Array.of(value & 0xff));
  }

  integer(value: number, bytes: 1 | 2 | 4, label: string): void {
    if (!Number.isInteger(value) || value < 0 || value >= 2 ** (8 * bytes)) {
      throw Error(`Package ${label} ${value} does not fit in ${bytes * 8} bits`);
    }
    const buffer = new Uint8Array(bytes);
    for (let i = 0; i < bytes; ++i) buffer[i] = Math.floor(value / 2 ** (i * 8)) & 0xff;
    this.chunks.push(buffer);
  }

  string(value: string, width: 1 | 2 | 4, label: string): void {
    const bytes = utf8.encode(value);
    this.integer(bytes.length, width, `${label} length`);
    this.chunks.push(bytes);
  }

  bytes(): Uint8Array {
    const result = new Uint8Array(this.chunks.reduce((size, chunk) => size + chunk.length, 0));
    let offset = 0;
    for (const chunk of this.chunks) {
      result.set(chunk, offset);
      offset += chunk.length;
    }
    return result;
  }
}

// Plain Uint8Array and TextEncoder, not Node's Buffer: Studio's browser compiler encodes packages too.
const utf8 = new TextEncoder();

const initKinds = { literal: 0, random: 1, bundle: 2 } as const;


/** Key table bytes, from u16 K through the last label; also the schema hash input. */
function keyTable(keys: readonly SetupKey[]): Uint8Array {
  const out = new Writer();
  out.integer(keys.length, 2, "key count");
  for (const key of keys) {
    out.integer(key.key, 4, "setup key");
    out.string(key.name, 1, "setup key name");
    // b0 a flag, b1-b2 where the value comes from: 0 the row, 1 the game-wide values, 2 the identifier the row matched;
    // b3 a list of names, whose range is how many; b4 one of a list of names, whose key follows the range.
    const source = key.source === "game" ? 1 : key.source === "identifier" ? 2 : 0;
    const list = key.names === undefined ? undefined : keys.find(item => item.name === key.names);
    if (key.names !== undefined && !list) throw Error(`setup key ${key.name} picks from no list of names`);
    out.integer((key.kind === "flag" ? 1 : 0) | source << 1 | (key.kind === "names" ? 8 : 0) | (list ? 16 : 0), 1, "setup key kind");
    out.integer(key.min, 4, "setup key minimum");
    out.integer(key.max, 4, "setup key maximum");
    if (list) out.integer(list.key, 4, "setup key names");
    out.integer(key.labels.length, 1, "label count");
    for (const label of key.labels) {
      out.string(label.label, 1, "setup label");
      out.integer(label.value, 4, "setup label value");
    }
  }
  return out.bytes();
}

/** A schedule step's action and clock as the package numbers them (`ScheduleStep` in include/bricks/tet/schedule.hpp). */
export const scheduleActions = ["start", "pause", "provision", "endProvision", "send"] as const;
export const scheduleClocks = ["gameTime", "after", "sinceStart"] as const;

/** How a late timeline entry is taken, as the package numbers it (`Late` in include/bricks/tet/root_type.hpp). */
const lateCodes = { now: 0, atItsTimeIfAlone: 1, atItsTime: 2 } as const;

/** The package's bytes; past `limit`, the 64 KiB a device caches unless the caller checks it, an error. */
export function encodeRuntimePackage(game: RuntimePackage, limit = maxPackageSize): Uint8Array {
  const problems = capacityProblems(game);
  if (problems.length) throw Error(problems.join("; "));
  const out = new Writer();
  out.integer(71, 1, "magic");
  // The format version, first: a device of another refuses the package before reading the rest (docs/storage.md).
  out.integer(formatVersion, 2, "format version");
  out.string(game.name, 2, "name"); out.integer(game.revision, 4, "revision");
  // b1–b2: corrections, 0 "pausedCorrectionsOnly", 2 "liveCorrections"; b3–b4: a pause heard late, as `lateCodes`;
  // b0 is 0. Every game may be paused.
  const reconciliation = { pausedCorrectionsOnly: 0, liveCorrections: 2 }[game.corrections ?? "pausedCorrectionsOnly"];
  out.integer(reconciliation << 1 | lateCodes[game.latePause ?? "now"] << 3, 1, "pause");
  out.integer(game.requiredRoot === "full" ? 1 : 0, 1, "root");

  const keys = [...game.keys].sort((a, b) => a.key - b.key);
  const table = keyTable(keys);
  out.integer(fnv1a32(table), 4, "schema hash");
  out.chunks.push(table);

  out.integer(game.environment.length, 1, "environment count");
  for (const init of game.environment) {
    out.integer(init.code, 4, "environment code");
    out.integer(initKinds[init.kind], 1, "environment initializer");
    out.integer(init.kind === "literal" ? init.value : init.kind === "random" ? init.min : init.key, 4, "environment value");
    out.integer(init.kind === "random" ? init.max : 0, 4, "environment maximum");
  }

  const index = new Map(keys.map((key, position) => [key.key, position]));
  out.integer(game.classes.length, 2, "class count");
  for (const device of game.classes) {
    out.string(device.name, 2, "class name");
    const listens = device.listens ?? [];
    out.integer(Number(device.root) | Number(device.ownerScoped) << 1 | Number(!!device.guest) << 2 |
      Number(!!device.advertise) << 3 | Number(listens.length > 0) << 4 | Number(!!device.responds) << 5 |
      Number(device.provisions !== undefined) << 6, 1, "class flags");
    if (device.guest) {
      const guest = device.guest;
      out.integer(guest.hosts, 4, "guest hosts");
      out.integer(guest.statePages, 1, "guest state pages");
    }
    if (device.advertise) {
      out.integer(device.advertise.periodMs, 4, "advertisement period");
      out.integer(device.advertise.values.length, 1, "advertised values");
      for (const value of device.advertise.values) {
        out.integer(value.code, 4, "advertised code");
        out.integer(value.width, 1, "advertised width");
        out.integer(value.min, 4, "advertised minimum");
      }
    }
    if (listens.length) {
      const sorted = [...listens].sort((a, b) => a.classIndex - b.classIndex);
      out.integer(sorted.reduce((mask, item) => (mask | 1 << item.classIndex) >>> 0, 0), 4, "heard classes");
      for (const item of sorted) out.integer(item.leaveMs, 4, "leave time");
    }
    if (device.responds) out.integer(device.responds, 4, "initiator classes");
    if (device.provisions !== undefined) out.integer(device.provisions, 1, "provisioned class");
    out.integer(device.requiredKeys.length, 1, "required key count");
    for (const key of device.requiredKeys) {
      const position = index.get(key);
      if (position === undefined) throw Error(`Class ${device.name} requires undeclared setup key ${key}`);
      out.integer(position, 2, "required key index");
    }
    out.string(device.logic, 4, "class logic");
  }

  const classIndex = new Map(game.classes.map((device, position) => [device.name, position]));
  const adapters = game.adapters.map(adapter => {
    const position = classIndex.get(adapter.className);
    if (position === undefined) throw Error(`Device adapter names unknown class ${adapter.className}`);
    if (!adapter.deviceType) throw Error(`Device adapter for class ${adapter.className} has an empty device type`);
    return { ...adapter, position };
  }).sort((a, b) => a.position - b.position || compareUtf8(a.deviceType, b.deviceType));
  out.integer(adapters.length, 2, "device adapter count");
  for (const [i, adapter] of adapters.entries()) {
    const previous = adapters[i - 1];
    if (previous && previous.position === adapter.position && previous.deviceType === adapter.deviceType) {
      throw Error(`Duplicate device adapter for class ${adapter.className} on device type ${adapter.deviceType}`);
    }
    out.integer(adapter.position, 2, "device adapter class");
    out.string(adapter.deviceType, 1, "device type");
    out.string(adapter.code, 4, "device adapter code");
  }

  const deviceTypes = [...game.deviceTypes ?? []].sort((a, b) => compareUtf8(a.deviceType, b.deviceType));
  out.integer(deviceTypes.length, 1, "device type count");
  for (const item of deviceTypes) {
    out.string(item.deviceType, 1, "device type");
    out.signed(item.touch, "touch threshold");
    out.signed(item.near, "near threshold");
    out.integer(item.neighborhoodBytes, 2, "neighborhood bytes");
    out.integer(item.transactionBytes, 2, "transaction bytes");
  }

  const published = [...game.published ?? []].sort((a, b) => a.code - b.code);
  out.integer(published.length, 1, "published value count");
  for (const value of published) {
    out.integer(value.code, 4, "published code");
    out.integer(value.width, 1, "published width");
  }
  out.integer(game.expectedHours ?? 8, 1, "expected hours");
  out.integer(game.autoMergeAfter ?? defaultAutoMergeAfter, 4, "auto merge delay");
  out.string(game.invariants ?? "", 4, "invariants");
  // The schedule: per step its action, clock, flags (b0 prepared, b1 the time is a setup key's game-wide value) and time
  // in seconds.
  const schedule = game.schedule ?? [];
  out.integer(schedule.length, 1, "schedule steps");
  for (const step of schedule) {
    out.integer(scheduleActions.indexOf(step.action), 1, "schedule action");
    out.integer(scheduleClocks.indexOf(step.clock), 1, "schedule clock");
    out.integer(Number(step.prepared) | Number(step.key !== undefined) << 1, 1, "schedule flags");
    out.integer(step.key ?? step.seconds, 4, "schedule time");
  }
  // The timeline event types not taken "now" when heard late: per type its code and how.
  const late = game.lateEvents ?? [];
  out.integer(late.length, 1, "late timeline events");
  for (const item of late) {
    out.integer(item.type, 1, "late type");
    out.integer(lateCodes[item.late], 1, "late");
  }

  const result = out.bytes();
  if (result.length > limit) {
    throw Error(`Package is ${result.length} bytes; the cache limit is ${maxPackageSize} bytes (64 KiB)`);
  }
  return result;
}
