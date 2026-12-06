import type ts from "typescript";
import type { Capture, NativeGame, RootRequest } from "./native-model.js";
import { layoutOf } from "./layout.js";
import { messageLayouts, ownComponents, targetSlots, transactionRules } from "./runtime-game.js";

/**
 * Per-game capacities of the device firmware, as C++ `bayou::device_limits` defines them in
 * `tet/include/bricks/tet/bayou/limits.hpp`; `device-limits.test.ts` checks that both agree. Games are cached and
 * loaded at run time, so the runtime build refuses a class that a device built from that firmware would reject.
 * Sizes and reasons: tet/docs/runtime.md#device-limits.
 */
export const deviceLimits = {
  fields: 64,
  targets: 8,
  events: 64,
  /** A game with a full root: the event code plus the recorded words of one event (inputs, reads, times). */
  payloadWords: 23,
  /** Capture definitions over all events of one class. */
  captures: 64,
  /**
   * Partial-root runtime: words of one record after its code (inputs, reads, game time; a reaction's or request's data).
   * Checked besides the frame's bytes: a datagram's one-byte varints would decode to 1,445 words.
   */
  recordWords: 255,
  /** Partial-root runtime: slots of one KeyedCounter. */
  keyedSlots: 16,
  /**
   * A class's state in bytes: its scalar fields at their widths, its own monotonic components and hidden values
   * (tet/docs/state-layout.md#budgets).
   */
  stateBytes: 256,
} as const;

export interface DeviceLimitProblem {
  /** The declaration to report at, when the build knows it. */
  node?: ts.Node;
  message: string;
}

/**
 * Every device capacity one runtime class exceeds, as build messages. In a pausable package every event also
 * records its creation time on the session clock, one more payload word. A partial-root runtime class (package ABI 2) has
 * the limits of `partialLimitProblems` instead of the 23-word payload.
 */
export function deviceLimitProblems(
  game: NativeGame, pausable = false, partial?: { requests: readonly RootRequest[] },
): DeviceLimitProblem[] {
  const problems: DeviceLimitProblem[] = [];
  const name = game.classInfo?.name ?? "game";
  const over = (count: number, limit: number, what: string) => {
    if (count > limit) problems.push({ message: `Class ${name} has ${count} ${what}; a device accepts at most ${limit}` });
  };
  // In a game with a full root, a device class that knows timeline events keeps one hidden state word, the timeline event number its history
  // holds (tet/docs/partial-root-games.md#timeline-events-in-games-with-a-full-root).
  const layouts = partial ? [] : messageLayouts(game, []);
  over(game.fields.length, deviceLimits.fields - (layouts.length ? 1 : 0),
    layouts.length ? "scalar fields (one more state word holds the timeline event number)" : "scalar fields");
  over(game.targets.length, deviceLimits.targets, "monotonic fields");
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

  const maxInputWords = deviceLimits.payloadWords - 1;
  for (const operation of game.operations) {
    const words = (operation.captures ?? [])
      .reduce((sum, capture) => sum + (capture.payloadWord ? capture.count : 0), 0);
    // A timed event also records its game time in the word after its inputs, and a pausable game its creation time.
    const limit = maxInputWords - (operation.timed ? 1 : 0) - (pausable ? 1 : 0);
    if (words > limit) {
      problems.push({
        node: operation.sourceNode,
        message: `Event ${name}.${operation.name} records ${words} input words; a device accepts at most ` +
          `${limit} (${deviceLimits.payloadWords} payload words, one of them the event code` +
          `${operation.timed ? ", one its recorded game time" : ""}${pausable ? ", one its creation time" : ""})`,
      });
    }
  }
  return problems;
}

/**
 * The partial-root runtime's per-class limits. A record's bytes are the one-frame check's (GAME1013) and its words are
 * checked here against `recordWords`; the class's own LVar component words share the state with its scalar fields, and
 * request rules and reactions are handler entries with captures, like events.
 */
function partialLimitProblems(game: NativeGame, requests: readonly RootRequest[]): DeviceLimitProblem[] {
  const problems: DeviceLimitProblem[] = [];
  const name = game.classInfo?.name ?? "game";
  const over = (count: number, limit: number, what: string) => {
    if (count > limit) problems.push({ message: `Class ${name} has ${count} ${what}; a device accepts at most ${limit}` });
  };
  const components = ownComponents(game).reduce((sum, index) => sum + targetSlots(game.targets[index]), 0);
  over(game.fields.length + components, deviceLimits.fields, "state words (scalar fields and its own LVar components)");
  for (const target of game.targets) over(targetSlots(target), deviceLimits.keyedSlots, `slots in KeyedCounter ${target.name}`);
  const rules = game.requests ?? [];
  const reactions = game.reactions ?? [];
  const parts = transactionRules(game);
  over(game.operations.length + rules.length + reactions.length + parts.length, deviceLimits.events,
    "events, request rules, reactions and transaction rules");
  const timelineEvents = game.package?.timelineEvents ?? [];
  const captures = game.operations.reduce((sum, operation) => sum + (operation.captures?.length ?? 0), 0) +
    rules.reduce((sum, rule) => sum + rule.captures.length, 0) +
    reactions.reduce((sum, reaction) => sum + timelineEvents.find(item => item.code === reaction.timelineEvent)!.data.length, 0) +
    parts.reduce((sum, part) => sum + part.captures.length, 0);
  over(captures, deviceLimits.captures, "captures in all events, request rules, reactions and transaction rules");
  over(messageLayouts(game, requests).length, deviceLimits.captures, "data groups in the requests it sends and timeline events it emits");
  // A record decodes into `recordWords` words, whatever bytes they take: the frame check bounds bytes only.
  const words = (captures: readonly Capture[]) => captures.reduce((sum, item) => sum + (item.payloadWord ? item.count : 0), 0);
  const record = (count: number, what: string, node?: ts.Node) => {
    if (count > deviceLimits.recordWords) {
      problems.push({ node, message: `${what} records ${count} words; a device's record holds at most ${deviceLimits.recordWords}` });
    }
  };
  for (const operation of game.operations) {
    record(words(operation.captures ?? []) + (operation.timed ? 1 : 0), `Event ${name}.${operation.name}`, operation.sourceNode);
  }
  for (const reaction of reactions) {
    const note = timelineEvents.find(item => item.code === reaction.timelineEvent)!;
    record(words([...note.data, ...reaction.physical ?? []]), `The reaction of ${name} to "${note.name}"`, reaction.sourceNode);
  }
  for (const rule of rules) record(words(rule.captures), `Request "${rule.name}"`, rule.sourceNode);
  return problems;
}
