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
 * `tet/include/bricks/tet/device_limits.hpp`; `device-limits.test.ts` checks that both agree. Games are cached and
 * loaded at run time, so the runtime build refuses a class that a device built from that firmware would reject.
 * Sizes and reasons: tet/docs/runtime.md#device-limits.
 */
export const deviceLimits = {
  fields: 64,
  targets: 8,
  events: 64,
  /**
   * A game with a full root: bytes of one event payload in RAM, in the journal and on the radio, its code and mark bytes
   * and its recorded values at their widths (tet/docs/state-layout.md#budgets).
   */
  payloadBytes: 96,
  /** Capture definitions over all events of one class (`device_limits::captures`). */
  captures: 64,
  /** Partial-root runtime: slots of one KeyedCounter. */
  keyedSlots: 16,
  /**
   * A class's state in bytes: its scalar fields at their widths, its own monotonic components and hidden values
   * (tet/docs/state-layout.md#budgets).
   */
  stateBytes: 256,
  /**
   * Default table budgets per device type: a neighbor entry takes `neighborBytes` and its beacon's
   * bytes; the transaction tables take `transactionTableBytes` and `initiatorBytes` per initiator.
   */
  neighborhoodBytes: 8192,
  neighborBytes: 26,
  transactionBytes: 2048,
  transactionTableBytes: 700,
  initiatorBytes: 15,
} as const;

/** The engine's memory for a class's logic and its adapter (`JsGame::arena_bytes`), and for the guest classes it hosts. */
export const arenaBytes = 24 * 1024;

export interface DeviceLimitProblem {
  /** The declaration to report at, when the build knows it. */
  node?: ts.Node;
  message: string;
}

/**
 * Every device capacity one runtime class exceeds, as build messages. In a pausable package every event also
 * records its creation time on the session clock, four more payload bytes. A partial-root runtime class (package ABI 2)
 * has the limits of `partialLimitProblems` instead of the payload's.
 */
export function deviceLimitProblems(
  game: GameModel, pausable = false, partial?: { requests: readonly RootRequest[] },
): DeviceLimitProblem[] {
  const problems: DeviceLimitProblem[] = [];
  const name = game.classInfo?.name ?? "game";
  const over = (count: number, limit: number, what: string) => {
    if (count > limit) problems.push({ message: `Class ${name} has ${count} ${what}; a device accepts at most ${limit}` });
  };
  // In a game with a full root, a device class that knows timeline events keeps one hidden u16, the timeline event number its history
  // holds (tet/docs/partial-root-games.md#timeline-events-in-games-with-a-full-root).
  const layouts = partial ? [] : messageLayouts(game, []);
  over(game.fields.length, deviceLimits.fields - (layouts.length ? 1 : 0),
    layouts.length ? "scalar fields (one more holds the timeline event number)" : "scalar fields");
  over(game.targets.length, deviceLimits.targets, "monotonic fields");
  over(game.containers?.length ?? 0, deviceLimits.fields, "containers");
  const layout = layoutOf(game, !!partial);
  if (layout.bytes > deviceLimits.stateBytes) {
    problems.push({ message: `Class ${name}'s state takes ${layout.bytes} B; a device holds at most ${deviceLimits.stateBytes} B` });
  }
  if (partial) return [...problems, ...partialLimitProblems(game, partial.requests)];

  // In a game with a full root, reactions are events of the class, each recording the timeline event number before the timeline event's data.
  const timelineEvents = game.package?.timelineEvents ?? [];
  const reactions = game.reactions ?? [];
  over(game.operations.length + reactions.length, deviceLimits.events, reactions.length ? "events and reactions" : "events");
  over(game.operations.reduce((sum, operation) => sum + (operation.captures?.length ?? 0), 0) +
    reactions.reduce((sum, reaction) => sum + 1 + timelineEvents.find(item => item.code === reaction.timelineEvent)!.data.length, 0),
  deviceLimits.captures, reactions.length ? "captures in all events and reactions" : "captures in all events");
  over(layouts.length, deviceLimits.captures, "data groups in the timeline events it knows");

  for (const operation of game.operations) {
    const bytes = eventPayloadBytes(operation, pausable);
    if (bytes > deviceLimits.payloadBytes) {
      problems.push({
        node: operation.sourceNode,
        message: `Event ${name}.${operation.name} takes ${bytes} B as a payload; a device accepts at most ` +
          `${deviceLimits.payloadBytes} B (its code and mark bytes and its recorded values at their widths)`,
      });
    }
  }
  return problems;
}

/**
 * What each device type's table budgets hold for each class that runs on it (has a device adapter for it; any class on
 * a device type the package does not name): neighbors at the widest beacon the class hears, and initiators. A budget
 * holding none is a problem. See tet/docs/neighborhood-interactions.md#limits.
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
 * Bytes of an event's payload in a game with a full root (tet/docs/state-layout.md#payloads):
 * the code and mark bytes, its recorded captures at their widths, a u32 game time if timed and, in a pausable game, a
 * u32 creation time.
 */
export function eventPayloadBytes(operation: { captures?: readonly Capture[]; timed?: boolean }, pausable = false): number {
  return 2 + valueBytes((operation.captures ?? []).filter(capture => capture.payloadWord)) +
    (operation.timed ? 4 : 0) + (pausable ? 4 : 0);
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
  for (const target of game.targets) over(targetSlots(target), deviceLimits.keyedSlots, `slots in KeyedCounter ${target.name}`);
  const rules = game.requests ?? [];
  const reactions = game.reactions ?? [];
  const parts = transactionRules(game);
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
