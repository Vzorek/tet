import type ts from "typescript";
import type { Capture, GameModel, RootTimelineEvent } from "./game-model.js";
import { fieldWidth, targetWidth, valueWidth } from "./layout.js";

/**
 * The one-frame size check: an event, request, reaction or beacon must fit one radio frame, without
 * fragmentation. Sizes are worst cases computed from declared ranges: records, requests and timeline
 * events, offers' data and beacons carry each value at its width (docs/storage.md),
 * frames' headers are varints at their worst case (run 5 bytes, sequences 5). See docs/errors.md, whose table these
 * constants are; `partial-authoring.test.ts` checks the datagram and the fixed bytes against C++ (`partial/frames.hpp`).
 */
export const partialFrames = {
  /**
   * One datagram: ESP-NOW v2's 1470 bytes less disnet's 16-byte EspNow and 7-byte Flood headers (`max_datagram_bytes`
   * in include/bricks/tet/codec.hpp).
   */
  datagramBytes: 1447,
  /** Journal record `E`: u8 kind, u32 session clock when it was made, u8 event code. */
  eventFixedBytes: 6,
  /** In a game with shared values, an `E` record's number of the write it made: a u32 (`write_number_bytes`). */
  writeNumberBytes: 4,
  /**
   * Journal record `L`: u8 kind, u16 timeline number, u8 type, u32 game time for a reaction's schedule, u8 whether the
   * reaction applied.
   */
  reactionFixedBytes: 9,
  /**
   * A request alone in a `0xc1` uplink frame: tag, session, the device's 6-byte id, its owner number, first sequence, u8
   * count, u8 length, u8 type.
   */
  requestFixedBytes: 25,
  /**
   * A `0xc0` state frame with the class's beacon and no LVar entries: tag, session, the sender's class, sequence, digest
   * and the entry count; the beacon runs to the frame's end. The sender is the mesh's origin, not in the frame.
   */
  beaconFixedBytes: 17,
  /**
   * A `0xc5` offer frame: tag, session, the sender's class, u8 type (8); transaction sequence and give-up time (10). The
   * data carry no count: the type fixes their layout. The initiator and the responder are the mesh's origin and target.
   */
  offerFixedBytes: 18,
  /**
   * A `0xc6` answers frame with one answer: tag, session, u8 count (7); the counterpart's place among the mesh's targets,
   * transaction sequence and u8 kind (7). An accept's answer follows its kind byte, at the type's widths.
   */
  answerFixedBytes: 14,
  /**
   * The responder's ending, its one journal record (`R`): u8 kind, u32 request sequence, u8 type 0 and the 60-byte
   * report, which holds the words (data, offer and answer); then the physical values its rule read, or 6 B for each of
   * at most 8 changes it held back. It travels to a full root as one uplink event.
   */
  endingRecordFixedBytes: 66,
  /** A recorded game time is a u32. */
  gameTimeBytes: 4,
  /**
   * One event of a `0xc1` uplink frame: the datagram less the frame's 18 header bytes and a two-byte length
   * (`UplinkFrame::max_event_bytes`). Under a full root every journal record travels as one (docs/rules.md).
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
 * The session's timeline lives in the session-control register, one datagram, so its game events share a byte budget with the
 * organizer's pauses (docs/sessions.md). These constants are `Timeline`'s in
 * include/bricks/tet/session_control.hpp; `timeline.test.ts` checks them against it.
 */
export const timelineBudget = {
  /**
   * Entry bytes: the datagram less the register's header (magic, format version, counter, session, root, game, setup
   * number, setup hash, kind of root), the entry count and the packet's clock (docs/sessions.md).
   */
  capacity: partialFrames.datagramBytes - (1 + 2 + 8 + 4 + 6 + 8 + 2 + 8 + 1 + 2 + 8),
  /** The first start at its widest: the type and an absolute time of up to 2^60. */
  firstStartBytes: 1 + 9,
  /** Kept for a root restart's pause, the start after it and one more restart's pause. */
  restartReserve: 3 * 6,
  /** Kept by game events for one more organizer pause and resume. */
  organizerReserve: 2 * 6,
  /** A game event's type, time difference and argument count at their widest. */
  eventFixedBytes: 1 + 5 + 1,
  /** A start or a pause: the type and the time difference. */
  boundaryBytes: 1 + 5,
  /** A scheduled start or pause: the type, the time difference, how much later it takes effect, and its step. */
  scheduledBytes: 1 + 5 + 5 + 2,
  /** A cancel: the type, the time difference and the entry it cancels. */
  cancelBytes: 1 + 5 + 2,
  /** A step's mark: the type, the time difference and the step. */
  stepBytes: 1 + 5 + 2,
  /** What a prepared game event takes beyond the same event for now: its type after the prepared type, how much later it
   * takes effect, and its step. */
  preparedBytes: 1 + 5 + 2,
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
  /** The frame-size code, 1013, unless another. */
  code?: number;
}

/**
 * Every construct of a package of `kind` that may not fit its frame. In a game with a full root every journal record
 * also travels to the root as one uplink event, so it must fit one.
 */
export function frameProblems(games: readonly GameModel[], kind: "partial" | "full"): FrameProblem[] {
  const problems: FrameProblem[] = [];
  const { datagramBytes, uplinkEventBytes } = partialFrames;
  const check = (node: ts.Node | undefined, what: string, fixed: number, variable: number, of: string,
    limit: number = datagramBytes) => {
    if (fixed + variable <= limit) return;
    problems.push({ node, message: `${what} may take ${fixed + variable} bytes (${fixed} fixed + ${variable} for ${of}); ` +
      (limit === datagramBytes ? `one radio frame holds ${datagramBytes}.` : `one uplink event holds ${limit}.`) });
  };
  const record: number = kind === "full" ? uplinkEventBytes : datagramBytes;
  const timelineEvents = games[0]?.package?.timelineEvents ?? [];
  for (const note of timelineEvents) {
    // One must fit the timeline's room for game events (`timelineDiagnostics` checks how many do).
    const timed = timelineEventBytes(note);
    if (timed > timelineShare) {
      problems.push({ node: note.sourceNode, message: `Timeline event "${note.name}" in the timeline may take ${timed} bytes ` +
        `(${timelineBudget.eventFixedBytes} fixed + ${timed - timelineBudget.eventFixedBytes} for its data); the timeline holds ` +
        `${timelineShare} for game events.` });
    }
    check(note.sourceNode, `Timeline event "${note.name}" in a device's journal (L record)`, partialFrames.reactionFixedBytes,
      capturedBytes(note.data), "its data", record);
  }
  for (const game of games) {
    const name = game.classInfo?.name ?? "game";
    for (const operation of game.operations) {
      const bytes = capturedBytes(operation.captures ?? []) + (operation.timed ? partialFrames.gameTimeBytes : 0);
      check(operation.sourceNode, `Event ${name}.${operation.name} in its journal record`,
        // In a game with shared values, also the number of the write it made.
        partialFrames.eventFixedBytes + (game.package?.shared?.length || game.package?.devices ? partialFrames.writeNumberBytes : 0), bytes,
        "inputs, recorded reads and game time", record);
    }
    // A reaction that reads physical state records those values in its L record, after the timeline event's data.
    for (const reaction of (game.reactions ?? []).filter(item => item.physical?.length)) {
      const note = timelineEvents.find(item => item.code === reaction.timelineEvent)!;
      check(reaction.sourceNode, `The reaction of ${name} to "${note.name}" in its journal record (L record)`,
        partialFrames.reactionFixedBytes, capturedBytes([...note.data, ...reaction.physical!]), "its data and physical values",
        record);
    }
    // An initiator's offer carries the data and the offer; an accept the answer; the responder's ending the words and
    // the physical values its rule reads.
    for (const part of game.transactions ?? []) {
      if (part.role === "initiator") {
        check(part.sourceNode, `Transaction "${part.name}" in a 0xc5 offer frame`, partialFrames.offerFixedBytes,
          valueBytes([...part.data, ...part.offer ?? []]), "its data and offer");
        check(part.sourceNode, `Transaction "${part.name}" in a 0xc6 accept`, partialFrames.answerFixedBytes,
          valueBytes(part.answer ?? []), "its answer");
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
    // The beacon is the advertised values' bytes at their widths, one block (docs/radio.md).
    const beacon = [...game.fields, ...game.targets]
      .filter(field => field.scope === "neighborhood" && field.section === "state" && field.ownerClass === code &&
        ("kind" in field || field.advertised !== false))
      .reduce((sum, field) => sum + ("kind" in field ? targetWidth(field) : fieldWidth(field)), 0);
    if (beacon) check(undefined, `The beacon of class ${name} in a 0xc0 state frame`, partialFrames.beaconFixedBytes, beacon,
      "its neighborhood values");
  }
  return problems;
}
