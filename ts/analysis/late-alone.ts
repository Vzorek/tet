import type ts from "typescript";
import { callbackWrites, type GameModel, type Late, type Operation, type RootTimelineEvent } from "./game-model.js";

/**
 * Warning: a timeline entry is placed at its time only if nothing in between involved another
 * (`late: "atItsTimeIfAlone"`), but a class's own events always involve others (docs/sessions.md#late-entries).
 */
export const lateAloneCode = 1026;

const scalarKinds = new Set<Operation["apply"][number]["kind"]>(["add", "subtract", "subtractClamped", "addClamped", "set"]);

/** What of `operation`'s action involves others, as the device's records would show it, in words; none if nothing. */
function involves(game: GameModel, operation: Operation): string | undefined {
  if (operation.start) return "starts a transaction";
  if (operation.contribution) return `raises its part of "${game.fields[operation.contribution.code - 1]?.name ?? "a value of the game"}"`;
  for (const action of operation.apply) {
    if (action.kind === "start") return "starts a transaction";
    if (action.kind === "send") return "sends a request to the root";
    if (action.kind === "share") return "changes a value of the game";
    if (action.kind === "contribute") return "raises a value of the game";
    const field = game.fields[action.code - 1];
    if (scalarKinds.has(action.kind) && field?.scope === "neighborhood") return `changes neighborhood field "${field.name}"${local(game, action.code)}`;
  }
  if (callbackWrites(game, operation.apply, "neighborhood")) return "changes a neighborhood field in its JS callback";
  return undefined;
}

/**
 * Advice for neighborhood field `code` of `game` that no resident reads over the radio and that the class passes on in
 * a message of a transaction: a message passes a local field on as well, so the field need not involve others.
 */
function local(game: GameModel, code: number): string {
  const field = game.fields[code - 1];
  if (field?.advertised !== false) return "";
  const passed = (game.transactions ?? []).some(part =>
    (part.role === "initiator" ? part.offer : part.answer)?.some(entry => entry.passOn === code));
  return passed ? ` (other classes read it only through a transaction's message, which passes a local field on too: make it local)` : "";
}

/** Where `operation` is, for the message: its file's name and line. */
function where(operation: Operation): string {
  const node = operation.periodNode ?? operation.sourceNode;
  if (!node) return operation.name;
  const file = node.getSourceFile();
  const line = file.getLineAndCharacterOfPosition(node.getStart(file)).line + 1;
  return `${operation.name} [${file.fileName.split("/").pop()}:${line}]`;
}

/**
 * A warning for each device class of `games` whose own events always involve others, when an entry is placed
 * `"atItsTimeIfAlone"`: the pause (`latePause`) or a timeline event of `events`. A tick or a timer that does so makes
 * every stretch longer than its period count; a button, every stretch in which it is pressed. `onEnter` and `onLeave`
 * involve others by nature: named only when they are all that does.
 */
export function lateAloneWarnings(games: readonly GameModel[], latePause: Late | undefined,
  events: readonly RootTimelineEvent[]): { node?: ts.Node; message: string }[] {
  const entries = [
    ...latePause === "atItsTimeIfAlone" ? ["the pause"] : [],
    ...events.filter(item => item.late === "atItsTimeIfAlone").map(item => `"${item.name}"`),
  ];
  if (!entries.length) return [];
  const which = entries.join(" and ");
  const out: { node?: ts.Node; message: string }[] = [];
  for (const game of games) {
    if (!game.classInfo || game.classInfo.root) continue;
    const name = game.classInfo.name;
    const own = game.operations.filter(operation => !operation.param && operation.schedule === undefined);
    const timed = own.filter(operation => !operation.encounter && (operation.tick || operation.due !== undefined));
    const pressed = own.filter(operation => !operation.encounter && !operation.tick && operation.due === undefined);
    const tick = timed.map(operation => ({ operation, what: involves(game, operation) })).find(item => item.what);
    if (tick) {
      out.push({ node: tick.operation.periodNode ?? tick.operation.sourceNode, message: `Class ${name}: late ` +
        `"atItsTimeIfAlone" of ${which} will almost never place it at its time, as ${where(tick.operation)} runs ` +
        `with no player and ${tick.what}, which involves others: a stretch longer than its period counts whole. ` +
        `Make it change only the class's local fields, or use late "atItsTime".` });
      continue;
    }
    const button = pressed.map(operation => ({ operation, what: involves(game, operation) })).find(item => item.what);
    if (button) {
      out.push({ node: button.operation.sourceNode, message: `Class ${name}: under late "atItsTimeIfAlone" of ` +
        `${which}, one ${where(button.operation)} in a stretch makes it count whole, as it ${button.what}, which ` +
        `involves others. Make it change only the class's local fields, or use late "atItsTime".` });
      continue;
    }
    const met = own.filter(operation => operation.encounter);
    if (met.length && met.length === own.length) {
      out.push({ node: met[0].sourceNode, message: `Class ${name}: under late "atItsTimeIfAlone" of ${which}, its ` +
        `only events are onEnter and onLeave, which involve others by nature: a stretch with any of them counts whole. ` +
        `Use late "atItsTime".` });
    }
  }
  return out;
}
