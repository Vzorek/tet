import type ts from "typescript";
import type { NativeGame } from "./native-model.js";

/**
 * Per-game capacities of the device firmware, as C++ `bayou::device_limits` defines them in
 * `tet/include/bricks/tet/bayou/limits.hpp`; `device-limits.test.ts` checks that both agree. Games are cached and
 * loaded at run time, so the runtime build refuses a class that a board built from that firmware would reject.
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
} as const;

export interface DeviceLimitProblem {
  /** The declaration to report at, when the build knows it. */
  node?: ts.Node;
  message: string;
}

/**
 * Every device capacity one runtime class exceeds, as build messages. In a `discard` package every event also
 * records its creation time on the session clock, one more payload word.
 */
export function deviceLimitProblems(game: NativeGame, pausedEvents: "keep" | "discard" = "keep"): DeviceLimitProblem[] {
  const problems: DeviceLimitProblem[] = [];
  const name = game.classInfo?.name ?? "game";
  const over = (count: number, limit: number, what: string) => {
    if (count > limit) problems.push({ message: `Class ${name} has ${count} ${what}; a board accepts at most ${limit}` });
  };
  over(game.fields.length, deviceLimits.fields, "scalar fields");
  over(game.targets.length, deviceLimits.targets, "monotonic fields");
  over(game.operations.length, deviceLimits.events, "events");
  over(game.operations.reduce((sum, operation) => sum + (operation.captures?.length ?? 0), 0), deviceLimits.captures,
    "captures in all events");

  const maxInputWords = deviceLimits.payloadWords - 1;
  for (const operation of game.operations) {
    const words = (operation.captures ?? [])
      .reduce((sum, capture) => sum + (capture.payloadWord ? capture.count : 0), 0);
    // A timed event also records its game time in the word after its inputs, and a discard game its creation time.
    const discard = pausedEvents === "discard";
    const limit = maxInputWords - (operation.timed ? 1 : 0) - (discard ? 1 : 0);
    if (words > limit) {
      problems.push({
        node: operation.sourceNode,
        message: `Event ${name}.${operation.name} records ${words} input words; a board accepts at most ` +
          `${limit} (${deviceLimits.payloadWords} payload words, one of them the event code` +
          `${operation.timed ? ", one its recorded game time" : ""}${discard ? ", one its creation time" : ""})`,
      });
    }
  }
  return problems;
}
