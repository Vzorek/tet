import ts from "typescript";
import type { GameModel } from "./game-model.js";

/** The interfaces a device hosts guests by, or is a guest by. */
export const interfaceNames: readonly string[] = ["nfc"];

/** A hardware event parameter's type: an unsigned number of 8, 16 or 32 bits. */
export type ParameterType = "u8" | "u16" | "u32";
/** A hardware event's parameters, by name, in the order its firmware posts them; `{}` for an event without any. */
export type EventParameterTypes = Readonly<Record<string, ParameterType>>;
/** A device type's hardware events, by name, each with its parameters. */
export type DeviceEventTable = Readonly<Record<string, EventParameterTypes>>;

/** The largest value of each parameter type. */
export const parameterMaxima: Readonly<Record<ParameterType, number>> = { u8: 0xff, u16: 0xffff, u32: 0xffff_ffff };

/**
 * The events of both Logic boards, as devices/logic/inputs.hpp names them: each button's gestures, then each cross's
 * chord, whose parameter `buttons` is the mask of its buttons, bit 0 up, 1 down, 2 left, 3 right, 4 enter
 * (docs/devices.md).
 */
const logicCrossButtons = ["up", "down", "left", "right", "enter"];
/** The gestures of a button of the bricks buttons component, by its names. */
const buttonGestures = ["pressed", "released", "clicked", "double_clicked", "hold_started", "hold_ended"];
export const logicEvents: DeviceEventTable = Object.fromEntries([
  ...["left", "right"].flatMap(cross => logicCrossButtons.flatMap(button =>
    buttonGestures.map(gesture => [`${cross}_${button}_${gesture}`, {}]))),
  ...["left", "right"].map(cross => [`${cross}_chord`, { buttons: "u8" }]),
]);

/**
 * The events of a RoboDeck, as devices/robodeck/inputs.hpp names them: `boot`, a press of BOOT; each D-pad button's
 * gestures; then the D-pad's chord, whose parameter `buttons` is the mask of its buttons, bit 0 up, 1 down, 2 left,
 * 3 right, as on a Logic board's cross (docs/devices.md).
 */
export const robodeckEvents: DeviceEventTable = Object.fromEntries([
  ["boot", {}],
  ...logicCrossButtons.slice(0, 4).flatMap(button => buttonGestures.map(gesture => [`${button}_${gesture}`, {}])),
  ["chord", { buttons: "u8" }],
]);

/** The events of the console's `in`, on a board without buttons of its own. */
const consoleEvents: DeviceEventTable = { tap: {}, light: {} };

/**
 * A root a device type can be (docs/devices.md#one-of-them-is-the-root): `partial`, `full` alone, or `full-via-computer`, the
 * gateway of a full root that runs on a computer (docs/full-root.md#on-a-computer), which every board can be.
 */
export type RootKind = "partial" | "full" | "full-via-computer";

/** The semaphore's buttons, SW1 and SW2: each one's gestures, by the bricks buttons component's names, then the chord, a
 * click of both, whose parameter `buttons` is their mask, bit 0 SW1, 1 SW2: always 0b11 (docs/devices.md). */
const semaphoreEvents: DeviceEventTable = Object.fromEntries([
  ...["sw1", "sw2"].flatMap(button => buttonGestures.map(gesture => [`${button}_${gesture}`, {}])),
  ["chord", { buttons: "u8" }],
]);

/**
 * What the repo's device types (devices) host and are guests of, the hardware events they make, by the names in
 * their firmware, with their parameters, and the roots they can be, as their `device.json` says. `generic` is any
 * device, so it is checked nowhere.
 */
const deviceTypes: Readonly<Record<string, { hosts?: readonly string[]; guestOf?: readonly string[];
  events?: DeviceEventTable; root?: readonly RootKind[] }>> = {
  rg_box: { hosts: ["nfc"], events: { ...consoleEvents, primary: {}, secondary: {}, back: {}, tick: {} }, root: ["partial", "full-via-computer"] },
  semaphore: { events: { ...consoleEvents, ...semaphoreEvents }, root: ["partial", "full-via-computer"] },
  "s3-root": { events: consoleEvents, root: ["partial", "full", "full-via-computer"] },
  "logic-v2.0": { events: logicEvents, root: ["partial", "full-via-computer"] },
  "logic-v2.1": { events: logicEvents, root: ["partial", "full-via-computer"] },
  robodeck: { events: robodeckEvents, root: ["partial", "full-via-computer"] },
  card: { guestOf: ["nfc"] },
};

/**
 * Names that a game's adapters may use for several device types at once: one file for each, built once per type. The
 * Logic boards differ in their pins only, so `logic` serves both (docs/screens.md).
 */
const deviceFamilies: Readonly<Record<string, readonly string[]>> = {
  logic: ["logic-v2.0", "logic-v2.1"],
};

/** The device types that an adapter declared for `name` runs on: a family's, or the one type. */
export const familyMembers = (name: string): readonly string[] => deviceFamilies[name] ?? [name];

/** The roots a device type can be, if it is one of the repo's boards. */
export const rootKinds = (deviceType: string): readonly RootKind[] | undefined => deviceTypes[deviceType]?.root;

/** Whether a game that needs a `full` or `partial` root can run with a device of the type as its root: alone, or as the
 * radio of a computer root when `computer` is true. */
export const canBeRoot = (deviceType: string, needs: "partial" | "full", computer = false): boolean => {
  const kinds = rootKinds(deviceType) ?? [];
  return needs === "partial" ? kinds.includes("partial") : kinds.includes("full") || (computer && kinds.includes("full-via-computer"));
};

/** The hardware events of a device type, with their parameters, if it is one of the repo's. */
export const deviceEvents = (deviceType: string): DeviceEventTable | undefined => deviceTypes[deviceType]?.events;

/**
 * The declaration of every device type's and family's hardware events, with their parameters, that
 * ts/games/authoring.d.ts holds between its `device events` markers, for `defineAdapter<C, T>` (docs/screens.md).
 * test/device-events.test.ts checks that it is current.
 */
export function deviceEventsDeclaration(): string {
  const tables: string[] = [];
  const entries: string[] = [];
  for (const name of [...Object.keys(deviceFamilies), ...Object.keys(deviceTypes)]) {
    const events = familyMembers(name).map(member => deviceTypes[member]?.events);
    if (!events.every(item => item && JSON.stringify(item) === JSON.stringify(events[0]))) continue;
    const table = "{\n" + Object.entries(events[0]!).map(([event, parameters]) => `  readonly ${event}: {` +
      Object.keys(parameters).map(parameter => ` readonly ${parameter}: number;`).join("") +
      (Object.keys(parameters).length ? " " : "") + "};\n").join("") + "}";
    if (!tables.includes(table)) tables.push(table);
    entries.push(`  readonly ${JSON.stringify(name)}: DeviceEvents${tables.indexOf(table)};\n`);
  }
  return tables.map((table, index) => `type DeviceEvents${index} = ${table};\n`).join("") +
    "/** The hardware events of the repo's device types and families, each with its parameters (ts/analysis/device-types.ts). */\n" +
    `export interface DeviceEvents {\n${entries.join("")}}\n`;
}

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
