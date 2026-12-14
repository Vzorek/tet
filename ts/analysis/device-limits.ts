import type ts from "typescript";
import type { Capture, GameModel, RootRequest } from "./game-model.js";
import { layoutOf } from "./layout.js";
import { valueBytes } from "./partial-frames.js";
import { messageLayouts, ownComponents, targetSlots, transactionRules } from "./runtime-game.js";
import type { RuntimePackage } from "./runtime-package.js";

/** Handler codes are one byte on the device (`JsGame`'s `api.arm`). */
const maxHandlerCode = 255;

/**
 * Per-game capacities of the device firmware, as C++ `bayou::device_limits` defines them in
 * `include/bricks/tet/device_limits.hpp`; `device-limits.test.ts` checks that both agree. Games are cached and
 * loaded at run time, so the runtime build refuses a class that a device built from that firmware would reject.
 * Sizes and reasons: docs/errors.md.
 */
export const deviceLimits = {
  fields: 64,
  targets: 8,
  events: 64,
  /** Capture definitions over all events of one class (`device_limits::captures`). */
  captures: 96,
  /** Entries of one `keyed` or `indexed` value of the game. */
  entries: 16,
  /** Values of the game of one package: the first page of the root's answer holds all of them. */
  gameValues: 177,
  /**
   * A class's state in bytes: its scalar fields at their widths, its own monotonic components and hidden values
   * (docs/errors.md).
   */
  stateBytes: 256,
  /**
   * Default table budgets per device type: a neighbor entry takes `neighborBytes` and its beacon's
   * bytes; the transaction tables take `transactionTableBytes` and `initiatorBytes` per initiator.
   */
  neighborhoodBytes: 8192,
  neighborBytes: 26,
  transactionBytes: 2048,
  transactionTableBytes: 1036,
  initiatorBytes: 15,
  /** Sides one class takes in transactions, an initiator's or a responder's part each (`transaction_sides`). */
  transactionSides: 16,
  /** Bytes of the writes one held part of a transaction holds back of values that are not amounts (`held_write_bytes`). */
  heldWriteBytes: 48,
} as const;

/** The engine's memory for a class's logic and its adapter (`JsGame::arena_bytes`), and for the guest classes it hosts. */
export const arenaBytes = 28 * 1024;

export interface DeviceLimitProblem {
  /** The declaration to report at, when the build knows it. */
  node?: ts.Node;
  message: string;
}

/**
 * Every device capacity one runtime class exceeds, as build messages: its state, and the limits of
 * `partialLimitProblems`. `requests` are the package's request types.
 */
export function deviceLimitProblems(game: GameModel, requests: readonly RootRequest[] = []): DeviceLimitProblem[] {
  const problems: DeviceLimitProblem[] = [];
  const name = game.classInfo?.name ?? "game";
  const over = (count: number, limit: number, what: string) => {
    if (count > limit) problems.push({ message: `Class ${name} has ${count} ${what}; a device accepts at most ${limit}` });
  };
  over(game.fields.length, deviceLimits.fields, "scalar fields");
  over(game.targets.length, deviceLimits.targets, "monotonic fields");
  over(game.containers?.length ?? 0, deviceLimits.fields, "containers");
  const layout = layoutOf(game);
  if (layout.bytes > deviceLimits.stateBytes) {
    problems.push({ message: `Class ${name}'s state takes ${layout.bytes} B; a device holds at most ${deviceLimits.stateBytes} B` });
  }
  return [...problems, ...partialLimitProblems(game, requests)];
}

/**
 * What each device type's table budgets hold for each class that runs on it (has a device adapter for it; any class on
 * a device type the package does not name): neighbors at the widest beacon the class hears, and initiators. A budget
 * holding none is a problem. See docs/errors.md.
 */
export function tableBudgets(pkg: RuntimePackage): { problems: string[]; printout: string } {
  const problems: string[] = [];
  const lines: string[] = [];
  const types = [...pkg.deviceTypes ?? [], {
    deviceType: "", neighborhoodBytes: deviceLimits.neighborhoodBytes, transactionBytes: deviceLimits.transactionBytes,
  }];
  for (const type of types) {
    const parts: string[] = [];
    const where = type.deviceType ? `device type ${type.deviceType}` : "other device types";
    for (const device of pkg.classes) {
      if (type.deviceType && !pkg.adapters.some(item => item.className === device.name && item.deviceType === type.deviceType)) continue;
      const held: string[] = [];
      if (device.listens?.length) {
        const width = Math.max(...device.listens.map(heard =>
          (pkg.classes[heard.classIndex].advertise?.values ?? []).reduce((sum, value) => sum + value.width, 0)));
        const neighbors = Math.floor(type.neighborhoodBytes / (deviceLimits.neighborBytes + width));
        held.push(`${neighbors} neighbors (${width} B beacons)`);
        if (!neighbors) problems.push(`Class ${device.name}'s neighbor table on ${where} holds no neighbor in ${type.neighborhoodBytes} B`);
      }
      if (device.responds) {
        const initiators = Math.max(0, Math.floor(
          (type.transactionBytes - deviceLimits.transactionTableBytes) / deviceLimits.initiatorBytes));
        held.push(`${initiators} initiators`);
        if (!initiators) problems.push(`Class ${device.name}'s transaction tables on ${where} hold no initiator in ${type.transactionBytes} B`);
      }
      if (held.length) parts.push(`${device.name} ${held.join(", ")}`);
    }
    if (parts.length) {
      lines.push(`${where} (${type.neighborhoodBytes} B neighbors, ${type.transactionBytes} B transactions): ${parts.join("; ")}`);
    }
  }
  return { problems, printout: lines.join("\n") };
}

/**
 * The partial-root runtime's per-class limits. A record's bytes are the one-frame check's (GAME1013); the class's own
 * LVar components share the state with its scalar fields, and request rules and reactions are handler entries
 * with captures, like events.
 */
function partialLimitProblems(game: GameModel, requests: readonly RootRequest[]): DeviceLimitProblem[] {
  const problems: DeviceLimitProblem[] = [];
  const name = game.classInfo?.name ?? "game";
  const over = (count: number, limit: number, what: string) => {
    if (count > limit) problems.push({ message: `Class ${name} has ${count} ${what}; a device accepts at most ${limit}` });
  };
  const components = ownComponents(game).reduce((sum, index) => sum + targetSlots(game.targets[index]), 0);
  over(game.fields.length + components, deviceLimits.fields, "state values (scalar fields and its own LVar components)");
  for (const target of game.targets) over(targetSlots(target), deviceLimits.entries, `entries of ${target.name}`);
  const rules = game.requests ?? [];
  const reactions = game.reactions ?? [];
  const parts = transactionRules(game);
  over(game.transactions?.length ?? 0, deviceLimits.transactionSides, "sides in transactions");
  over(game.operations.length + rules.length + reactions.length + parts.length, deviceLimits.events,
    "events, request rules, reactions and transaction rules");
  // The arms of branched rules take handler codes after the entries', which are bytes.
  over([...rules, ...reactions, ...parts].reduce((sum, rule) => sum + (rule.arms?.length ?? 0),
    game.operations.length + rules.length + reactions.length + parts.length), maxHandlerCode, "handler codes, the arms of branched rules included");
  const timelineEvents = game.package?.timelineEvents ?? [];
  const captures = game.operations.reduce((sum, operation) => sum + (operation.captures?.length ?? 0), 0) +
    rules.reduce((sum, rule) => sum + rule.captures.length, 0) +
    reactions.reduce((sum, reaction) => sum + timelineEvents.find(item => item.code === reaction.timelineEvent)!.data.length, 0) +
    parts.reduce((sum, part) => sum + part.captures.length, 0);
  over(captures, deviceLimits.captures, "captures in all events, request rules, reactions and transaction rules");
  over(messageLayouts(game, requests).length, deviceLimits.captures, "data groups in the requests it sends and timeline events it emits");
  return problems;
}
