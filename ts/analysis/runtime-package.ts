import type { CardLayout } from "./card-layout.js";
import type { AdvertisedValue } from "./neighborhood.js";
import type { DistanceThreshold, EnvironmentInitializer, SetupKey } from "./native-model.js";
import { fnv1a32 } from "./setup-keys.js";

/** What a package sets for one device type. */
export type DeviceTypeSettings = DistanceThreshold & { neighborhoodBytes: number; transactionBytes: number };

/** The cache's largest object (`Library::max_object_size`). */
export const maxPackageSize = 64 * 1024;

/**
 * Index capacities of package v4, as C++ `PackageIndex` and `Setup::max_values` decode them: a device reserves room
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
 * TET package v4. Logic is stored once per class; device adapters once per
 * (class, device type). Setup metadata lets a root validate rows without running JS.
 */
export interface RuntimePackage {
  name: string;
  revision: number;
  /** Whether the root may pause a run; a pausable game discards events made during a pause. */
  allowPause?: boolean;
  /** Whether the full root may reconcile local state; absent means "never" (neighborhood-interactions.md). */
  remoteReconciliation?: "never" | "always";
  requiredRoot: "partial" | "full";
  /** How many hours a run is expected to last, 1 to 255; absent means 8 (definePackage's `expectedHours`). */
  expectedHours?: number;
  /** The execution ABI: 1 (default) Bayou replicas, 2 the partial-root runtime. */
  abi?: 1 | 2;
  keys: readonly SetupKey[];
  environment: readonly EnvironmentInitializer[];
  classes: readonly {
    name: string;
    singleton: boolean;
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
   * history's environment components, as one block in this order (tet/docs/publications.md#frames).
   */
  published?: readonly { code: number; width: number }[];
  /** The invariant bundle a full root runs over its views of every device (tet/docs/neighborhood-interactions.md#game-invariants). */
  invariants?: string;
}

class Writer {
  readonly chunks: Buffer[] = [];

  u64(value: bigint, label: string): void {
    if (value < 0n || value >= 1n << 64n) throw Error(`Package ${label} ${value} does not fit in 64 bits`);
    const buffer = Buffer.alloc(8);
    buffer.writeBigUInt64LE(value);
    this.chunks.push(buffer);
  }

  signed(value: number, label: string): void {
    if (!Number.isInteger(value) || value < -128 || value > 127) throw Error(`Package ${label} ${value} does not fit in 8 bits`);
    const buffer = Buffer.alloc(1);
    buffer.writeInt8(value);
    this.chunks.push(buffer);
  }

  integer(value: number, bytes: 1 | 2 | 4, label: string): void {
    if (!Number.isInteger(value) || value < 0 || value >= 2 ** (8 * bytes)) {
      throw Error(`Package ${label} ${value} does not fit in ${bytes * 8} bits`);
    }
    const buffer = Buffer.alloc(bytes);
    buffer.writeUIntLE(value, 0, bytes);
    this.chunks.push(buffer);
  }

  string(value: string, width: 1 | 2 | 4, label: string): void {
    const bytes = Buffer.from(value, "utf8");
    this.integer(bytes.length, width, `${label} length`);
    this.chunks.push(bytes);
  }

  bytes(): Buffer {
    return Buffer.concat(this.chunks);
  }
}

const initKinds = { literal: 0, random: 1, bundle: 2 } as const;

function compareBytes(a: string, b: string): number {
  return Buffer.compare(Buffer.from(a, "utf8"), Buffer.from(b, "utf8"));
}

/** Key table bytes, from u16 K through the last label; also the schema hash input. */
function keyTable(keys: readonly SetupKey[]): Buffer {
  const out = new Writer();
  out.integer(keys.length, 2, "key count");
  for (const key of keys) {
    out.integer(key.key, 4, "setup key");
    out.string(key.name, 1, "setup key name");
    out.integer(key.kind === "flag" ? 1 : 0, 1, "setup key kind");
    out.integer(key.min, 4, "setup key minimum");
    out.integer(key.max, 4, "setup key maximum");
    out.integer(key.labels.length, 1, "label count");
    for (const label of key.labels) {
      out.string(label.label, 1, "setup label");
      out.integer(label.value, 4, "setup label value");
    }
  }
  return out.bytes();
}

export function encodeRuntimePackage(game: RuntimePackage): Uint8Array {
  const problems = capacityProblems(game);
  if (problems.length) throw Error(problems.join("; "));
  const out = new Writer();
  out.integer(71, 1, "magic");
  out.string(game.name, 2, "name"); out.integer(game.revision, 4, "revision");
  // b0 0: the root refuses to pause. 1: pausable, and the commitment authority skips events made during a pause.
  // b1–b2: remote reconciliation, 0 never, 2 always.
  const reconciliation = { never: 0, always: 2 }[game.remoteReconciliation ?? "never"];
  out.integer((game.allowPause ? 1 : 0) | reconciliation << 1, 1, "pause");
  out.integer(game.requiredRoot === "full" ? 1 : 0, 1, "root");
  // 1: runtime Bayou JS, never the legacy monotonic modification protocol. 2: the partial-root runtime's exports, which
  // firmware before them refuses instead of misrunning (tet/docs/partial-root-games.md#6-deletions).
  out.integer(game.abi ?? 1, 1, "abi");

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
    out.integer(Number(device.singleton) | Number(device.ownerScoped) << 1 | Number(!!device.guest) << 2 |
      Number(!!device.advertise) << 3 | Number(listens.length > 0) << 4 | Number(!!device.responds) << 5 |
      Number(device.provisions !== undefined) << 6, 1, "class flags");
    if (device.guest) {
      const guest = device.guest;
      out.integer(guest.hosts, 4, "guest hosts");
      for (const ring of guest.ring) out.integer(ring, 1, "guest ring");
      for (const [value, label] of [[guest.statePages, "state pages"], [guest.targets, "targets"],
        [guest.entryBytes, "entry bytes"]] as const) {
        out.integer(value, 1, `guest ${label}`);
      }
      out.u64(guest.recorded, "guest recorded events");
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
  }).sort((a, b) => a.position - b.position || compareBytes(a.deviceType, b.deviceType));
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

  const deviceTypes = [...game.deviceTypes ?? []].sort((a, b) => compareBytes(a.deviceType, b.deviceType));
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
  out.string(game.invariants ?? "", 4, "invariants");

  const result = out.bytes();
  if (result.length > maxPackageSize) {
    throw Error(`Package is ${result.length} bytes; the cache limit is ${maxPackageSize} bytes (64 KiB)`);
  }
  return result;
}
