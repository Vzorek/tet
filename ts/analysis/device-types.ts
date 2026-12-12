import ts from "typescript";
import type { GameModel } from "./game-model.js";

/** The interfaces a device hosts guests by, or is a guest by. */
export const interfaceNames: readonly string[] = ["nfc"];

/**
 * A root a device type can be (docs/devices.md#one-of-them-is-the-root): `partial`, `full` alone, or `full-via-computer`, the
 * radio of a full root that runs on a computer (docs/full-root.md#on-a-computer).
 */
export type RootKind = "partial" | "full" | "full-via-computer";

/**
 * What the repo's device types (devices) host and are guests of, the hardware events they make, by the names in
 * their firmware, and the roots they can be, as their `device.json` says. `generic` is any device, so it is checked
 * nowhere.
 */
const deviceTypes: Readonly<Record<string, { hosts?: readonly string[]; guestOf?: readonly string[];
  events?: readonly string[]; root?: readonly RootKind[] }>> = {
  rg_box: { hosts: ["nfc"], events: ["tap", "light", "primary", "secondary", "back", "tick"], root: ["partial"] },
  semaphore: { events: ["tap", "light"], root: ["partial", "full-via-computer"] },
  "s3-root": { events: ["tap", "light"], root: ["partial", "full"] },
  logic2: { events: ["left_up", "left_down", "left_left", "left_right", "left_enter",
    "right_up", "right_down", "right_left", "right_right", "right_enter"], root: ["partial", "full-via-computer"] },
  card: { guestOf: ["nfc"] },
};

/** The roots a device type can be, if it is one of the repo's boards. */
export const rootKinds = (deviceType: string): readonly RootKind[] | undefined => deviceTypes[deviceType]?.root;

/** Whether a game that needs a `full` or `partial` root can run with a device of the type as its root: alone, or as the
 * radio of a computer root when `computer` is true. */
export const canBeRoot = (deviceType: string, needs: "partial" | "full", computer = false): boolean => {
  const kinds = rootKinds(deviceType) ?? [];
  return needs === "partial" ? kinds.includes("partial") : kinds.includes("full") || (computer && kinds.includes("full-via-computer"));
};

/** The hardware events of a device type, if it is one of the repo's. */
export const deviceEvents = (deviceType: string): readonly string[] | undefined => deviceTypes[deviceType]?.events;

/** What a guest class's devices are: so far always cards. */
const guestType = "card";

/**
 * Refuses a class that meets its guests on a device type they cannot visit: each adapter of a host class, and of a guest
 * class, whose adapters are by its hosts' device types (docs/cards.md). `declared` is what
 * `definePackage({ deviceTypes })` says that types host.
 */
export function interfaceProblems(games: readonly GameModel[],
    adapters: readonly { className: string; deviceType: string; node?: ts.Node }[],
    declared: Readonly<Record<string, readonly string[]>>): { message: string; node?: ts.Node }[] {
  const problems: { message: string; node?: ts.Node }[] = [];
  const needs = deviceTypes[guestType].guestOf!;

  for (const [index, game] of games.entries()) {
    const name = game.classInfo?.name;
    const guests = game.guest ? [name] : games.filter(item => item.guest?.hosts.includes(index)).map(item => item.classInfo!.name);
    if (!guests.length) continue;

    for (const { className, deviceType, node } of adapters) {
      const hosts = declared[deviceType] ?? deviceTypes[deviceType]?.hosts ?? [];
      if (className !== name || deviceType === "generic" || needs.some(item => hosts.includes(item))) continue;
      problems.push({ node, message: `A ${guestType} cannot visit a device of type "${deviceType}": guest class ` +
        `${guests.map(item => `"${item}"`).join(", ")} needs a host that hosts ${needs.join(" or ")}` +
        `${game.guest ? "" : `, and class "${name}" hosts it there`}. If that type does, say so: ` +
        `definePackage({ deviceTypes: { ${JSON.stringify(deviceType)}: { hosts: ${JSON.stringify(needs)} } } }).` });
    }
  }
  return problems;
}
