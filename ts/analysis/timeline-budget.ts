import ts from "typescript";
import type { GameModel } from "./game-model.js";
import { timelineBudget, timelineEventBytes, timelineShare } from "./partial-frames.js";
import type { ScopedRootVerification } from "./scoped-verification.js";
import { organizerPushes, pushBound } from "./rule-lifetime.js";

export { timelineBudget, timelineEventBytes, timelineShare };

/** Code of the timeline budget's information and warnings. */
export const timelineCode = 1015;

/**
 * The most the game's schedule writes into the timeline, out of the bytes game events share (docs/sessions.md#the-games-schedule):
 * each step a mark, as `next` or `skip` writes one for a prepared step too; a step on demand its start or pause, a
 * provisioning step a pause before it, and a `send` step its timeline event at its widest; a prepared step its scheduled
 * entry, or its prepared event, and once more with a cancel when its time moves once. Each further move costs a cancel and an entry more, which
 * the build cannot bound: every pause before a step by game time moves it.
 */
export function scheduleBytes(game: GameModel, rootClass?: GameModel): number {
  const { boundaryBytes, scheduledBytes, cancelBytes, stepBytes } = timelineBudget;
  const notes = game.package?.timelineEvents ?? [];
  return (game.package?.schedule ?? []).reduce((sum, step, index) => {
    if (step.prepared && step.action !== "send") return sum + stepBytes + 2 * scheduledBytes + cancelBytes;
    if (step.action === "provision") return sum + stepBytes + 2 * boundaryBytes;
    if (step.action !== "send") return sum + stepBytes + boundaryBytes;
    // The root's event that sends it is the root class's.
    const operation = (rootClass ?? game).operations.find(item => item.schedule === index);
    const push = operation?.apply.find(action => action.kind === "push");
    const note = push && notes.find(item => item.code === push.code);
    const event = note ? timelineEventBytes(note) : timelineBudget.eventFixedBytes;
    // A prepared event, with its time and step, written twice with a cancel between, as a prepared start is.
    return sum + stepBytes + (step.prepared ? 2 * (event + timelineBudget.preparedBytes) + cancelBytes : event);
  }, 0);
}

/**
 * The timeline's information line and warnings (GAME1015), the game's schedule taken out of the bytes game events share
 * (`scheduleBytes`): how many of the widest events are guaranteed to fit, and
 * whether that is few; each type the root may push more often than fits, or without a bound; and, when every type is
 * bounded, whether the bounded total may overflow. A type of which even one event cannot fit is the frame check's
 * error (GAME1013, `frameProblems`). A type's bound is `once`'s analysis (proven at most once), else the counters that
 * stop the root's rules that push it (`pushBound` of `rootClass`), else none.
 */
export function timelineDiagnostics(game: GameModel, root: ScopedRootVerification | undefined, rootClass?: GameModel): ts.Diagnostic[] {
  // The organizer's changes of runtime params are few, and refused when the timeline is full.
  // A lasting one's end is no entry: it comes by each device's clock.
  const notes = (game.package?.timelineEvents ?? []).filter(item => !item.param && item.ends === undefined);
  const out: ts.Diagnostic[] = [];
  const report = (node: ts.Node | undefined, category: ts.DiagnosticCategory, messageText: string) => out.push({
    file: node?.getSourceFile(), start: node?.getStart(), length: node?.getWidth(), source: "GAME", code: timelineCode,
    category, messageText,
  });
  const schedule = scheduleBytes(game, rootClass);
  if (schedule > timelineShare) {
    report(undefined, ts.DiagnosticCategory.Warning, `The game's schedule may take up to ${schedule} bytes of the timeline; it holds ` +
      `${timelineShare}, so some of its steps may wait for good.`);
  }
  if (notes.length === 0) return out;
  // The schedule's entries come out of the same bytes as the game's events.
  const share = Math.max(0, timelineShare - schedule);
  const less = schedule ? ` (${timelineShare} less up to ${schedule} for the game's schedule)` : "";
  const widest = notes.reduce((best, note) => timelineEventBytes(note) > timelineEventBytes(best) ? note : best);
  const bytes = timelineEventBytes(widest);
  const fit = Math.floor(share / bytes);
  report(widest.sourceNode, ts.DiagnosticCategory.Message, `The timeline holds at least ${fit} timeline events of the widest ` +
    `type, "${widest.name}" (${bytes} bytes each), in ${share} bytes${less}; each organizer pause and resume takes 12 of them.`);
  if (fit < timelineBudget.fewEvents) {
    report(widest.sourceNode, ts.DiagnosticCategory.Warning, `Only ${fit} timeline events of type "${widest.name}" are guaranteed ` +
      `to fit the timeline (fewer than ${timelineBudget.fewEvents}); once it is full the root refuses further pushes and ` +
      "the game goes on without them.");
  }
  const refused = "once the timeline is full the root refuses further pushes and the game goes on without them.";
  let bounded = true;
  let warned = false;
  let total = 0;
  for (const note of notes) {
    const result = root?.timelineEvents.find(item => item.timelineEvent === note.name);
    if (result?.emitters.length === 0) continue;
    const size = timelineEventBytes(note);
    if (result?.once.status === "proven") {
      total += size;
      continue;
    }
    const limit = rootClass && pushBound(rootClass, note.code);
    if (limit) {
      total += limit.count * size;
      if (limit.count * size <= share) continue;
      warned = true;
      report(note.sourceNode, ts.DiagnosticCategory.Warning, `Timeline event "${note.name}" may be pushed up to ${limit.count} times ` +
        `in one session (${limit.rules.join("; ")}), ${size} bytes each; the timeline holds ${share} bytes${less}, about ` +
        `${Math.floor(share / size)} of them: ${refused}`);
      continue;
    }
    bounded = false;
    const why = !result ? "the verifier did not run" : result.once.status === "disproven"
      ? `${result.once.counterexample.check}` : `unverified: ${result.once.reason}`;
    const organizer = rootClass && organizerPushes(rootClass, note.code)
      ? ` Only the organizer's inputs push it: about ${Math.floor(share / size)} fit.` : "";
    report(note.sourceNode, ts.DiagnosticCategory.Warning, `Timeline event "${note.name}" may be pushed an unbounded number of ` +
      `times in one session (${why}); ${refused}${organizer}`);
  }
  if (bounded && !warned && total > share) {
    report(undefined, ts.DiagnosticCategory.Warning, `The timeline events the root may push take up to ${total} bytes in one session; ` +
      `the timeline holds ${share}${less}, so the root may refuse some of them.`);
  }
  return out;
}
