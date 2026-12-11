import type ts from "typescript";
import type { Capture, GameModel, RootTimelineEvent } from "./game-model.js";
import { fieldWidth, targetWidth, valueWidth } from "./layout.js";
import { deviceLimits } from "./device-limits.js";

/**
 * The one-frame size check: an event, request, reaction or beacon must fit one radio frame, without
 * fragmentation. Sizes are worst cases computed from declared ranges: records, requests and timeline
 * events, offers' data and beacons carry each value at its width (tet/docs/state-layout.md#values-in-records-payloads-and-frames),
 * frames' headers are varints at their worst case (run 5 bytes, sequences 5). See tet/docs/partial-root-games.md#one-frame-size-check, whose table these
 * constants are; `partial-authoring.test.ts` checks the datagram and the fixed bytes against C++ (`partial/frames.hpp`).
 */
export const partialFrames = {
  /**
   * One datagram: ESP-NOW v2's 1470 bytes less disnet's 16-byte EspNow and 7-byte Flood headers (`max_datagram_bytes`
   * in tet/include/bricks/tet/codec.hpp).
   */
  datagramBytes: 1447,
  /** Journal record `E`: u8 kind, u32 session clock when it was made, u8 event code. */
  eventFixedBytes: 6,
  /**
   * Journal record `L`: u8 kind, u16 timeline number, u8 type, u32 game time for a reaction's schedule, u8 whether the
   * reaction applied.
   */
  reactionFixedBytes: 9,
  /**
   * A request alone in a `0xc1` uplink frame: tag, run, the device's 6-byte id, first sequence, u8 count, u8 length,
   * u8 type.
   */
  requestFixedBytes: 20,
  /**
   * A `0xc0` state frame with the class's beacon and no LVar entries: tag, run, the 6-byte id, sequence, digest and
   * the entry count; the beacon runs to the frame's end.
   */
  beaconFixedBytes: 22,
  /**
   * A `0xc5` offer frame: tag, run, the sender's 6-byte id, u8 type (13); the responder's 6-byte id, transaction
   * sequence and give-up time (16). The data carry no count: the type fixes their layout.
   */
  offerFixedBytes: 29,
  /**
   * The responder's ending, its one journal record (`R`): u8 kind, u16 request sequence, u8 type 0 and the 28-byte
   * report, which holds the data; then the physical values its rule read, or 6 B for each of at most 8 changes it held back. It travels to a full root as one uplink event.
   */
  endingRecordFixedBytes: 32,
  /** A recorded game time is a u32. */
  gameTimeBytes: 4,
  /**
   * One event of a `0xc1` uplink frame: the datagram less the frame's 18 header bytes and a two-byte length
   * (`UplinkFrame::max_event_bytes`). Under a full root every journal record travels as one (neighborhood-interactions.md).
   */
  uplinkEventBytes: 1427,
} as const;

/** Bytes of a u32 varint holding at most `max`. */
export function varintBytes(max: number): number {
  return max < 2 ** 7 ? 1 : max < 2 ** 14 ? 2 : max < 2 ** 21 ? 3 : max < 2 ** 28 ? 4 : 5;
}

/** Bytes of values at their widths: each element of each capture at the width of its declared maximum. */
export function valueBytes(captures: readonly Pick<Capture, "max" | "count">[]): number {
  return captures.reduce((sum, capture) => sum + capture.count * valueWidth(capture.max), 0);
}

/** Bytes of the recorded values: those of each recorded capture, at their widths. */
function capturedBytes(captures: readonly Capture[]): number {
  return valueBytes(captures.filter(capture => capture.payloadWord));
}

/**
 * The run's timeline lives in the run-control register, one datagram, so its game events share a byte budget with the
 * organizer's pauses (tet/docs/distribution.md#the-timeline). These constants are `Timeline`'s in
 * tet/include/bricks/tet/run_control.hpp; `timeline.test.ts` checks them against it.
 */
export const timelineBudget = {
  /**
   * Entry bytes: the datagram less the register's header, four u64 identities, the member and entry counts and the
   * packet's clock. The members themselves travel in their own packet (tet/docs/distribution.md#joining).
   */
  capacity: partialFrames.datagramBytes - (1 + 4 * 8 + 2 + 2 + 8),
  /** The first start at its widest: the type and an absolute time of up to 2^60. */
  firstStartBytes: 1 + 9,
  /** Kept for a root restart's pause, the start after it and one more restart's pause. */
  restartReserve: 3 * 6,
  /** Kept by game events for one more organizer pause and resume. */
  organizerReserve: 2 * 6,
  /** A game event's type, time difference and argument count at their widest. */
  eventFixedBytes: 1 + 5 + 1,
  /** Below this many worst-case events guaranteed to fit, the build warns. */
  fewEvents: 16,
} as const;

/** Bytes game events may take when the organizer has not paused: what is left after the first start and the reserves. */
export const timelineShare = timelineBudget.capacity - timelineBudget.firstStartBytes - timelineBudget.restartReserve -
  timelineBudget.organizerReserve;

/** A timeline event's bytes at its widest. */
export function timelineEventBytes(note: RootTimelineEvent): number {
  return timelineBudget.eventFixedBytes + capturedBytes(note.data);
}

export interface FrameProblem {
  node?: ts.Node;
  message: string;
  /** 1005 for the 8-word slot of a game with a full root; otherwise the frame-size code, 1013. */
  code?: number;
}

/**
 * Every construct of a package of `kind` that may not fit its frame. With `uploaded` (a game with a full root in the
 * default mode, built for `LocalPlay`) every journal record also travels to the root as one uplink event, so it must fit one.
 */
export function frameProblems(games: readonly GameModel[], kind: "partial" | "full", uploaded = false): FrameProblem[] {
  const problems: FrameProblem[] = [];
  const { datagramBytes, uplinkEventBytes } = partialFrames;
  const check = (node: ts.Node | undefined, what: string, fixed: number, variable: number, of: string,
    limit: number = datagramBytes) => {
    if (fixed + variable <= limit) return;
    problems.push({ node, message: `${what} may take ${fixed + variable} bytes (${fixed} fixed + ${variable} for ${of}); ` +
      (limit === datagramBytes ? `one radio frame holds ${datagramBytes}.` : `one uplink event holds ${limit}.`) });
  };
  const record: number = uploaded ? uplinkEventBytes : datagramBytes;
  const timelineEvents = games[0]?.package?.timelineEvents ?? [];
  for (const note of timelineEvents) {
    // One must fit the timeline's room for game events (`timelineDiagnostics` checks how many do).
    const timed = timelineEventBytes(note);
    if (timed > timelineShare) {
      problems.push({ node: note.sourceNode, message: `Timeline event "${note.name}" in the timeline may take ${timed} bytes ` +
        `(${timelineBudget.eventFixedBytes} fixed + ${timed - timelineBudget.eventFixedBytes} for its data); the timeline holds ` +
        `${timelineShare} for game events.` });
    }
    if (kind === "partial" || uploaded) {
      check(note.sourceNode, `Timeline event "${note.name}" in a device's journal (L record)`, partialFrames.reactionFixedBytes,
        capturedBytes(note.data), "its data", record);
    }
  }
  if (kind === "full" && !uploaded) {
    for (const game of games) {
      for (const reaction of game.reactions ?? []) {
        const note = timelineEvents.find(item => item.code === reaction.timelineEvent)!;
        // Its code and mark bytes, the u16 timeline event number, the data and, if it schedules, its game time.
        const data = valueBytes(note.data);
        const bytes = 4 + data + (reaction.timed ? partialFrames.gameTimeBytes : 0);
        if (bytes > deviceLimits.payloadBytes) {
          problems.push({ node: reaction.sourceNode, code: 1005, message: `The reaction of ${game.classInfo?.name} to ` +
            `"${note.name}" takes ${bytes} B as a payload (${data} B of data${reaction.timed ? " and its game time" : ""}); ` +
            `a device accepts at most ${deviceLimits.payloadBytes} B.` });
        }
      }
    }
    return problems;
  }
  for (const game of games) {
    const name = game.classInfo?.name ?? "game";
    for (const operation of game.operations) {
      const bytes = capturedBytes(operation.captures ?? []) + (operation.timed ? partialFrames.gameTimeBytes : 0);
      check(operation.sourceNode, `Event ${name}.${operation.name} in its journal record`,
        // In a game with shared values, also the number of the write it made.
        partialFrames.eventFixedBytes + (game.package?.shared?.length ? 2 : 0), bytes,
        "inputs, recorded reads and game time", record);
    }
    // A reaction that reads physical state records those values in its L record, after the timeline event's data.
    for (const reaction of (game.reactions ?? []).filter(item => item.physical?.length)) {
      const note = timelineEvents.find(item => item.code === reaction.timelineEvent)!;
      check(reaction.sourceNode, `The reaction of ${name} to "${note.name}" in its journal record (L record)`,
        partialFrames.reactionFixedBytes, capturedBytes([...note.data, ...reaction.physical!]), "its data and physical values",
        record);
    }
    // An initiator's offer carries the data; the responder's ending the data and the physical values its rule reads.
    for (const part of game.transactions ?? []) {
      if (part.role === "initiator") {
        check(part.sourceNode, `Transaction "${part.name}" in a 0xc5 offer frame`, partialFrames.offerFixedBytes,
          valueBytes(part.data), "its data");
      } else {
        check(part.sourceNode, `The response of ${name} to transaction "${part.name}" in its ending (R record)`,
          partialFrames.endingRecordFixedBytes, valueBytes(part.respond?.physical ?? []),
          "the physical values its rule reads", uplinkEventBytes);
      }
    }
    for (const request of game.requests ?? []) {
      check(request.sourceNode, `Request "${request.name}" in a 0xc1 request frame`, partialFrames.requestFixedBytes,
        capturedBytes(request.captures), "its data");
    }
    const code = game.classInfo?.code;
    // The beacon is the advertised values' bytes at their widths, one block (state-layout.md#frames-and-cards).
    const beacon = [...game.fields, ...game.targets]
      .filter(field => field.scope === "neighborhood" && field.section === "state" && field.ownerClass === code &&
        ("kind" in field || field.advertised !== false))
      .reduce((sum, field) => sum + ("kind" in field ? targetWidth(field) : fieldWidth(field)), 0);
    if (beacon) check(undefined, `The beacon of class ${name} in a 0xc0 state frame`, partialFrames.beaconFixedBytes, beacon,
      "its neighborhood values");
  }
  return problems;
}
