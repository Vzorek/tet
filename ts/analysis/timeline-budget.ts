import ts from "typescript";
import type { GameModel } from "./game-model.js";
import { timelineBudget, timelineEventBytes, timelineShare } from "./partial-frames.js";
import type { ScopedRootVerification } from "./scoped-verification.js";

export { timelineBudget, timelineEventBytes, timelineShare };

/** Code of the timeline budget's information and warnings. */
export const timelineCode = 1015;

/**
 * The timeline's information line and warnings (GAME1015): how many of the widest events are guaranteed to fit, and
 * whether that is few; each type the root may push without a bound the verifier proves; and, when every type is
 * bounded, whether the bounded total may overflow. A type of which even one event cannot fit is the frame check's
 * error (GAME1013, `frameProblems`). The bound is `once`'s analysis: proven at most once, or unbounded.
 */
export function timelineDiagnostics(game: GameModel, root: ScopedRootVerification | undefined): ts.Diagnostic[] {
  // The organizer's changes of runtime params are few, and refused when the timeline is full.
  const notes = (game.package?.timelineEvents ?? []).filter(item => !item.param);
  if (notes.length === 0) return [];
  const out: ts.Diagnostic[] = [];
  const report = (node: ts.Node | undefined, category: ts.DiagnosticCategory, messageText: string) => out.push({
    file: node?.getSourceFile(), start: node?.getStart(), length: node?.getWidth(), source: "GAME", code: timelineCode,
    category, messageText,
  });
  const widest = notes.reduce((best, note) => timelineEventBytes(note) > timelineEventBytes(best) ? note : best);
  const bytes = timelineEventBytes(widest);
  const fit = Math.floor(timelineShare / bytes);
  report(widest.sourceNode, ts.DiagnosticCategory.Message, `The timeline holds at least ${fit} timeline events of the widest ` +
    `type, "${widest.name}" (${bytes} bytes each), in ${timelineShare} bytes; each organizer pause and resume takes 12 of them.`);
  if (fit < timelineBudget.fewEvents) {
    report(widest.sourceNode, ts.DiagnosticCategory.Warning, `Only ${fit} timeline events of type "${widest.name}" are guaranteed ` +
      `to fit the timeline (fewer than ${timelineBudget.fewEvents}); once it is full the root refuses further pushes and ` +
      "the game goes on without them.");
  }
  let bounded = true;
  let total = 0;
  for (const note of notes) {
    const result = root?.timelineEvents.find(item => item.timelineEvent === note.name);
    if (result?.emitters.length === 0) continue;
    if (result?.once.status === "proven") {
      total += timelineEventBytes(note);
      continue;
    }
    bounded = false;
    const why = !result ? "the verifier did not run" : result.once.status === "disproven"
      ? `${result.once.counterexample.check}` : `unverified: ${result.once.reason}`;
    report(note.sourceNode, ts.DiagnosticCategory.Warning, `Timeline event "${note.name}" may be pushed an unbounded number of ` +
      `times in one session (${why}); once the timeline is full the root refuses further pushes and the game goes on ` +
      "without them.");
  }
  if (bounded && total > timelineShare) {
    report(undefined, ts.DiagnosticCategory.Warning, `The timeline events the root may push take up to ${total} bytes in one session; ` +
      `the timeline holds ${timelineShare}, so the root may refuse some of them.`);
  }
  return out;
}
