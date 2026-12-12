import type ts from "typescript";
import { slowTickPeriod } from "./device-class.js";
import { callbackWrites, type GameModel, type Operation } from "./game-model.js";
import { valueBytes } from "./partial-frames.js";

/** Warning: a tick under a second apart, and what its firings cost in journal records and radio. */
export const tickCostCode = 1025;

/** The smallest journal a device has, a `semaphore`'s or an `rg_box`'s (docs/storage.md). */
export const smallestJournalBytes = 576 * 1024;
/** A journal record's own bytes: its length and checksum (Chronicler), its kind, the session clock and the event code. */
const recordBytes = 3 + 1 + 4 + 1;
const scalarKinds = new Set<Operation["apply"][number]["kind"]>(["add", "subtract", "subtractClamped", "addClamped", "set"]);
const outwardKinds = new Set<Operation["apply"][number]["kind"]>(["contribute", "share", "send", "push", "start"]);

/** Bytes of one firing's journal record: its own and what the event recorded. */
export function firingBytes(operation: Operation): number {
  return recordBytes + valueBytes((operation.captures ?? []).filter(capture => capture.payloadWord)) + (operation.timed ? 4 : 0);
}

/** Whether other devices hear a field: a neighborhood field that some resident reads (`Field.advertised`). */
const heard = (field: GameModel["fields"][number] | undefined) => field?.scope === "neighborhood" && field.advertised !== false;

/** Whether a firing of `operation` reaches other devices: it changes a neighborhood or global value, or sends. */
function outward(game: GameModel, operation: Operation): boolean {
  return !!operation.contribution || operation.apply.some(action => outwardKinds.has(action.kind) ||
    scalarKinds.has(action.kind) && heard(game.fields[action.code - 1])) ||
    callbackWrites(game, operation.apply, "neighborhood");
}

/**
 * A warning for each tick of `games` whose least period is under `slowTickPeriod`: one journal record per firing,
 * and how many hours of them the smallest journal holds against the session's `expectedHours`; and radio, if its
 * firings change values other devices hear.
 */
export function tickCostWarnings(games: readonly GameModel[], expectedHours: number): { node?: ts.Node; message: string }[] {
  const out: { node?: ts.Node; message: string }[] = [];
  const seen = new Set<ts.Node | Operation>();
  for (const game of games) {
    for (const operation of game.operations) {
      const tick = operation.tick;
      // The arms of a branched tick are one tick.
      if (!tick || tick.period >= slowTickPeriod || seen.has(operation.periodNode ?? operation)) continue;
      seen.add(operation.periodNode ?? operation);
      const bytes = firingBytes(operation);
      const perHour = bytes * 3_600_000 / tick.period;
      const hours = smallestJournalBytes / perHour;
      const shown = (value: number) => value >= 10 ? Math.round(value).toString() : value.toFixed(1);
      out.push({ node: operation.periodNode ?? operation.sourceNode, message: `A tick every ${tick.period} ms ` +
        `writes up to one journal record of about ${bytes} B a firing, ${shown(perHour / 1024)} KB an hour: a 576 KB journal ` +
        `holds about ${shown(hours)} h of them${hours < expectedHours ? `, under the session's expected ${expectedHours} h` : ""}.` +
        (outward(game, operation) ? " Each firing also changes a value other devices hear, which goes out by radio." : "") });
    }
  }
  return out;
}
