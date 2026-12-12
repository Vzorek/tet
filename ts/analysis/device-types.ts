import ts from "typescript";
import type { GameModel } from "./game-model.js";

/** The interfaces a device hosts guests by, or is a guest by. */
export const interfaceNames: readonly string[] = ["nfc"];

/**
 * The events of both Logic boards, as devices/logic/inputs.hpp names them: each button's gestures, then each cross's
 * chords, every set of two or more of its buttons in the order of their masks (docs/devices.md).
 */
const logicCrossButtons = ["up", "down", "left", "right", "enter"];
const logicGestures = ["pressed", "released", "clicked", "double_clicked", "hold_started", "hold_ended"];
export const logicEvents: readonly string[] = [
  ...["left", "right"].flatMap(cross => logicCrossButtons.flatMap(button => logicGestures.map(gesture => `${cross}_${button}_${gesture}`))),
  ...["left", "right"].flatMap(cross => Array.from({ length: 1 << logicCrossButtons.length }, (_, mask) => mask)
    .filter(mask => logicCrossButtons.filter((_, bit) => mask & (1 << bit)).length >= 2)
    .map(mask => `${cross}_chord_${logicCrossButtons.filter((_, bit) => mask & (1 << bit)).join("_")}`)),
];

/**
 * What the repo's device types (devices) host and are guests of, and the hardware events they make, by the names in
 * their firmware. `generic` is any device, so it is checked nowhere.
 */
const deviceTypes: Readonly<Record<string, { hosts?: readonly string[]; guestOf?: readonly string[]; events?: readonly string[] }>> = {
  rg_box: { hosts: ["nfc"], events: ["tap", "light", "primary", "secondary", "back", "tick"] },
  semaphore: { events: ["tap", "light"] },
  "s3-root": { events: ["tap", "light"] },
  "logic-v2.0": { events: logicEvents },
  "logic-v2.1": { events: logicEvents },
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
