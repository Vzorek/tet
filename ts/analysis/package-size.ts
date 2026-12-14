import { maxPackageSize, type RuntimePackage } from "./runtime-package.js";

// What a package's bytes go to (docs/compiler.md#package-size): each class's logic, each device adapter, the invariants,
// and the rest, its tables and names. The build prints it, and breaks the 64 KiB error down by it.

export interface PackageSizes {
  /** The package's bytes, and the most a device caches. */
  total: number;
  limit: number;
  /** Each class's logic, in bytes, in package order. */
  classes: { name: string; logic: number }[];
  /** Each device adapter's code, in bytes. */
  adapters: { className: string; deviceType: string; code: number }[];
  /** The invariants' code, in bytes; 0 for none. */
  invariants: number;
  /** The tables, names and lengths around them. */
  rest: number;
}

const utf8 = new TextEncoder();

/** What takes the bytes of `game`, encoded as `total` bytes. */
export function packageSizes(game: RuntimePackage, total: number): PackageSizes {
  const bytes = (text: string) => utf8.encode(text).length;
  const classes = game.classes.map(item => ({ name: item.name, logic: bytes(item.logic) }));
  const adapters = game.adapters.map(item => ({ className: item.className, deviceType: item.deviceType, code: bytes(item.code) }));
  const invariants = bytes(game.invariants ?? "");
  const counted = classes.reduce((sum, item) => sum + item.logic, 0) + adapters.reduce((sum, item) => sum + item.code, 0) + invariants;
  return { total, limit: maxPackageSize, classes, adapters, invariants, rest: total - counted };
}

/** The sizes as the build prints them: the total against the limit, then each part, largest first. */
export function formatSizes(sizes: PackageSizes): string {
  const percent = Math.round(sizes.total * 100 / sizes.limit);
  const parts = [
    ...sizes.classes.map(item => [`class ${item.name}`, item.logic] as const),
    ...sizes.adapters.map(item => [`adapter ${item.className} on ${item.deviceType}`, item.code] as const),
    ...sizes.invariants ? [["invariants", sizes.invariants] as const] : [],
    ["tables and names", sizes.rest] as const,
  ].sort((a, b) => b[1] - a[1]);
  return [`package ${sizes.total} of ${sizes.limit} bytes (${percent}%)`, ...parts.map(([name, size]) => `  ${name}: ${size} bytes`)]
    .join("\n");
}
