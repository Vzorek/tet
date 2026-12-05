import type ts from "typescript";
import type { NativeGame, RootRequest } from "./native-model.js";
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
  /** The event code plus the recorded input words of one event. */
  payloadWords: 8,
  /** Capture definitions over all events of one class. */
  captures: 64,
  /** Partial-root runtime: words of one record after its code (inputs, reads, game time); the frame check keeps within it. */
  recordWords: 182,
  /** Partial-root runtime: slots of one KeyedCounter. */
  keyedSlots: 16,
} as const;

export interface DeviceLimitProblem {
  /** The declaration to report at, when the build knows it. */
  node?: ts.Node;
  message: string;
}

/**
 * Every device capacity one runtime class exceeds, as build messages. In a pausable package every event also
 * records its creation time on the session clock, one more payload word. A partial-root runtime class (package ABI 2) has
 * the limits of `partialLimitProblems` instead of the 8-word payload.
 */
export function deviceLimitProblems(
  game: NativeGame, pausable = false, partial?: { requests: readonly RootRequest[] },
): DeviceLimitProblem[] {
  const problems: DeviceLimitProblem[] = [];
  const name = game.classInfo?.name ?? "game";
  const over = (count: number, limit: number, what: string) => {
    if (count > limit) problems.push({ message: `Class ${name} has ${count} ${what}; a device accepts at most ${limit}` });
  };
  // In a game with a full root, a device class that knows notifications keeps one hidden state word, the notice number its history
  // holds (tet/docs/partial-root-games.md#notifications-in-games-with-a-full-root).
  const layouts = partial ? [] : messageLayouts(game, []);
  over(game.fields.length, deviceLimits.fields - (layouts.length ? 1 : 0),
    layouts.length ? "scalar fields (one more state word holds the notice number)" : "scalar fields");
  over(game.targets.length, deviceLimits.targets, "monotonic fields");
  if (partial) return [...problems, ...partialLimitProblems(game, partial.requests)];

  // In a game with a full root, reactions are events of the class, each recording the notice number before the notification's data.
  const notifications = game.package?.notifications ?? [];
  const reactions = game.reactions ?? [];
  over(game.operations.length + reactions.length, deviceLimits.events, reactions.length ? "events and reactions" : "events");
  over(game.operations.reduce((sum, operation) => sum + (operation.captures?.length ?? 0), 0) +
    reactions.reduce((sum, reaction) => sum + 1 + notifications.find(item => item.code === reaction.notification)!.data.length, 0),
  deviceLimits.captures, reactions.length ? "captures in all events and reactions" : "captures in all events");
  over(layouts.length, deviceLimits.captures, "data groups in the notifications it knows");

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
 * The partial-root runtime's per-class limits. A record's size is the one-frame check's (GAME1013), which also keeps it
 * within `recordWords`; instead the class's own LVar component words share the state with its scalar fields, and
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
  const notifications = game.package?.notifications ?? [];
  const captures = game.operations.reduce((sum, operation) => sum + (operation.captures?.length ?? 0), 0) +
    rules.reduce((sum, rule) => sum + rule.captures.length, 0) +
    reactions.reduce((sum, reaction) => sum + notifications.find(item => item.code === reaction.notification)!.data.length, 0) +
    parts.reduce((sum, part) => sum + part.captures.length, 0);
  over(captures, deviceLimits.captures, "captures in all events, request rules, reactions and transaction rules");
  over(messageLayouts(game, requests).length, deviceLimits.captures, "data groups in the requests it sends and notifications it emits");
  return problems;
}
