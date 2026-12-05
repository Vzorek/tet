import type ts from "typescript";
import type { Capture, NativeGame } from "./native-model.js";

/**
 * The one-frame size check: an event, request, notification or beacon must fit one radio frame, without
 * fragmentation. Sizes are worst cases computed from declared ranges; headers take their worst case
 * (run 5 bytes, owner 2, sequences 5). See tet/docs/partial-root-games.md#one-frame-size-check, whose table these
 * constants are; `partial-authoring.test.ts` checks the datagram and the fixed bytes against C++ (`partial/frames.hpp`).
 */
export const partialFrames = {
  /**
   * One datagram: ESP-NOW v2's 1470 bytes less disnet's 16-byte EspNow and 7-byte Flood headers (`max_datagram_bytes`
   * in tet/include/bricks/tet/bayou/codec.hpp).
   */
  datagramBytes: 1447,
  /** Journal record `E`: u8 kind, u8 event code. */
  eventFixedBytes: 2,
  /** Journal record `N`: u8 kind, varint number (5), u8 type, varint game time (5), for a reaction's schedule. */
  reactionFixedBytes: 12,
  /** A request alone in a `0xc1` uplink frame: tag, run, owner, first sequence, u8 count, u8 length, u8 type. */
  requestFixedBytes: 16,
  /** A notice alone in a `0xc4` frame: tag, run, first number, u8 count, u8 type. */
  noticeFixedBytes: 13,
  /** A `0xc0` state frame with the class's beacon and no LVar entries: tag, run, owner, sequence, digest, two counts. */
  beaconFixedBytes: 19,
  /**
   * A `0xc5` offers frame with one offer: tag, run, sender, u8 count (9); responder, transaction sequence, u8 type,
   * give-up time, u8 data count (14).
   */
  offerFixedBytes: 23,
  /**
   * The responder's journal record `A`: u8 kind, initiator, transaction sequence, u8 type, the offer's give-up time,
   * u8 verdict, its own give-up time; then the data and the physical values its rule read.
   */
  answerRecordFixedBytes: 20,
  /** A transaction's data word or recorded physical value, at its worst. */
  transactionWordBytes: 5,
  /** A recorded game time is any u32. */
  gameTimeBytes: 5,
  /** Games with a full root: a reaction is a Bayou operation in the 8-word slot (reaction code, notification number, data). */
  slotWords: 8,
} as const;

/** Bytes of a u32 varint holding at most `max`. */
export function varintBytes(max: number): number {
  return max < 2 ** 7 ? 1 : max < 2 ** 14 ? 2 : max < 2 ** 21 ? 3 : max < 2 ** 28 ? 4 : 5;
}

/** Worst-case bytes of recorded words: each element of each capture with a payload word, at its declared maximum. */
function capturedBytes(captures: readonly Capture[]): number {
  return captures.reduce((sum, capture) => sum + (capture.payloadWord ? capture.count * varintBytes(capture.max) : 0), 0);
}

export interface FrameProblem {
  node?: ts.Node;
  message: string;
  /** 1005 for the 8-word slot of a game with a full root; otherwise the frame-size code, 1013. */
  code?: number;
}

/** Every construct of a package of `kind` that may not fit its frame. */
export function frameProblems(games: readonly NativeGame[], kind: "partial" | "full"): FrameProblem[] {
  const problems: FrameProblem[] = [];
  const { datagramBytes } = partialFrames;
  const check = (node: ts.Node | undefined, what: string, fixed: number, variable: number, of: string) => {
    if (fixed + variable <= datagramBytes) return;
    problems.push({ node, message: `${what} may take ${fixed + variable} bytes (${fixed} fixed + ${variable} for ${of}); ` +
      `one radio frame holds ${datagramBytes}.` });
  };
  const notifications = games[0]?.package?.notifications ?? [];
  for (const note of notifications) {
    const bytes = capturedBytes(note.data);
    check(note.sourceNode, `Notification "${note.name}" in a 0xc4 notices frame`, partialFrames.noticeFixedBytes, bytes, "its data");
    if (kind === "partial") {
      check(note.sourceNode, `Notification "${note.name}" in a device's journal (N record)`, partialFrames.reactionFixedBytes,
        bytes, "its data");
    }
  }
  if (kind === "full") {
    for (const game of games) {
      for (const reaction of game.reactions ?? []) {
        const note = notifications.find(item => item.code === reaction.notification)!;
        const dataWords = note.data.reduce((sum, item) => sum + item.count, 0);
        // A reaction that schedules also records its game time, one more word.
        const words = 2 + dataWords + (reaction.timed ? 1 : 0);
        if (words > partialFrames.slotWords) {
          problems.push({ node: reaction.sourceNode, code: 1005, message: `The reaction of ${game.classInfo?.name} to ` +
            `"${note.name}" is a history operation of ${words} words (its code, the notification number and ` +
            `${dataWords} data words${reaction.timed ? ", one its recorded game time" : ""}); in a game with a full root a slot holds ${partialFrames.slotWords}.` });
        }
      }
    }
    return problems;
  }
  for (const game of games) {
    const name = game.classInfo?.name ?? "game";
    for (const operation of game.operations) {
      const bytes = capturedBytes(operation.captures ?? []) + (operation.timed ? partialFrames.gameTimeBytes : 0);
      check(operation.sourceNode, `Event ${name}.${operation.name} in its journal record`, partialFrames.eventFixedBytes, bytes,
        "inputs, recorded reads and game time");
    }
    // A reaction that reads physical state records those values in its N record, after the notification's data.
    for (const reaction of (game.reactions ?? []).filter(item => item.physical?.length)) {
      const note = notifications.find(item => item.code === reaction.notification)!;
      check(reaction.sourceNode, `The reaction of ${name} to "${note.name}" in its journal record (N record)`,
        partialFrames.reactionFixedBytes, capturedBytes([...note.data, ...reaction.physical!]), "its data and physical values");
    }
    // An initiator's offer carries the data; the responder's A record the data and the physical values its rule reads.
    for (const part of game.transactions ?? []) {
      const data = part.data.reduce((sum, item) => sum + item.count, 0);
      if (part.role === "initiator") {
        check(part.sourceNode, `Transaction "${part.name}" in a 0xc5 offers frame`, partialFrames.offerFixedBytes,
          partialFrames.transactionWordBytes * data, "its data");
      } else {
        const physical = (part.respond?.physical ?? []).length;
        check(part.sourceNode, `The response of ${name} to transaction "${part.name}" in its journal record (A record)`,
          partialFrames.answerRecordFixedBytes, partialFrames.transactionWordBytes * (data + physical),
          "its data and the physical values its rule reads");
      }
    }
    for (const request of game.requests ?? []) {
      check(request.sourceNode, `Request "${request.name}" in a 0xc1 request frame`, partialFrames.requestFixedBytes,
        capturedBytes(request.captures), "its data");
    }
    const code = game.classInfo?.code;
    const beacon = [...game.fields, ...game.targets]
      .filter(field => field.scope === "neighborhood" && field.section === "state" && field.ownerClass === code)
      .reduce((sum, field) => {
        const max = "kind" in field ? (field.kind === "flag" ? 1 : 0xffff_ffff) : field.max ?? 0xffff_ffff;
        return sum + 1 + varintBytes(max);
      }, 0);
    if (beacon) check(undefined, `The beacon of class ${name} in a 0xc0 state frame`, partialFrames.beaconFixedBytes, beacon,
      "a field index and value per neighborhood field");
  }
  return problems;
}
