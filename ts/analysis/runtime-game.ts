import { layoutOf, targetWidth, type Layout } from "./layout.js";
import { containerActions, operationPredicates, ruleArms, type GameModel, type Action, type Capture, type Operand, type Operation, type Predicate, type Field, type RootRequest, type RuleArm, type Target } from "./game-model.js";

/**
 * Executable game code, not an action table. Numeric IDs match the wire ABI. In a full package with a root class, a
 * device class's reactions are events of its history after its own: their first recorded word is the timeline event number,
 * the timeline event's data follow, and their guard sits inside the action, so a timeline event is applied once whatever the
 * guard (tet/docs/partial-root-games.md#timeline-events-in-games-with-a-full-root). A game with a full root sends no requests.
 */
export function runtimeGameSource(game: GameModel): string {
  const reactions = game.reactions ?? [];
  const timelineEvents = game.package?.timelineEvents ?? [];
  const clamps = addsClamped([...ruleActions(game), ...game.operations.flatMap(item => item.reconcile)]);
  const lines = [
    '// Generated executable Bayou game. State and transaction validation remain native.',
    '(function(api) {',
    // Untimed games keep their former bytes; only timers need the recorded game time.
    `  var n = { read: api.read, capture: api.capture, set: api.set, add: api.add, subtract: api.subtract, subtractClamped: api.subtractClamped${
      clamps ? ", addClamped: api.addClamped" : ""}${
      game.operations.some(operation => operation.timed) || reactions.some(reaction => reaction.timed) ? ", eventTime: api.eventTime" : ""}${
      ids(game)} };`,
    `  api.configure(${!!game.classInfo}, ${game.classInfo?.code ?? 1});`,
  ];
  // A full root keeps monotonic fields in its stable ledger, not in the state: they have no place in the layout.
  const layout = layoutOf(game, false);
  for (const [index, field] of game.fields.entries()) {
    // Setup is supplied by the session before a replica is constructed. Literal
    // defaults are also registered, so legacy defineGame needs no setup record.
    lines.push(`  api.field(${JSON.stringify(definition(game, field, index, placed(layout, index)))});`);
  }
  containerFields(game, layout, lines);
  for (const [index, target] of game.targets.entries()) {
    lines.push(`  api.target(${JSON.stringify(definition(game, target, index, [0, 0]))}, ${target.kind === "flag" ? 0 : 2});`);
  }
  // Physical fields by index, with their ranges, as in a partial-root runtime class.
  for (const [index, field] of (game.physical ?? []).entries()) lines.push(`  api.physical(${index}, ${field.min}, ${field.max});`);
  for (const [index, operation] of game.operations.entries()) {
    const threshold = operationPredicates(game, operation).find(p => p.source === "target");
    const stable = operation.contribution;
    lines.push(`  api.event(${index + 1}, ${!!operation.rejectOnSubmit}, ${stable ? threshold ? 2 : 1 : 0}, ${stable ? stable.code - 1 : 255}, ${stable?.value ?? 0}, ${threshold ? threshold.code - 1 : 255}, ${threshold?.value ?? 0});`);
    for (const capture of (operation.captures ?? []).filter(item => !item.observe)) {
      lines.push(`  api.captureDefinition(${index + 1}, ${capture.code}, ${capture.min}, ${capture.max}, ${capture.count}, ${Number(capture.payloadWord !== undefined)});`);
    }
    // The device's reads after the inputs, as under a partial root: neighbors, their values and when they were heard,
    // physical values and global values (neighborhood-interactions.md#both-kinds-of-root).
    observe(index + 1, operation.captures ?? []);
    if (operation.timed) lines.push(`  api.recordTime(${index + 1});`);
    if (operation.due !== undefined) lines.push(`  api.schedule(${index + 1}, ${operation.due - 1});`);
    if (operation.encounter) lines.push(`  api.encounter(${index + 1}, ${operation.encounter === "enter" ? 1 : 2}, ${sourceRank(game, operation)});`);
    if (operation.next) lines.push(`  api.arm(${index + 1}, ${operation.next});`);
    if (operation.tick) lines.push(`  api.tick(${index + 1}, ${operation.tick.period}, ${operation.tick.maxMerge});`);
  }
  for (const [index, reaction] of reactions.entries()) {
    const entry = game.operations.length + index + 1;
    const data = timelineEvents.find(item => item.code === reaction.timelineEvent)!.data;
    lines.push(`  api.event(${entry}, true, 0, 255, 0, 255, 0);`);
    lines.push(`  api.captureDefinition(${entry}, ${eventNumberCapture}, 1, ${0xffff}, 1, 1);`);
    for (const capture of data) {
      lines.push(`  api.captureDefinition(${entry}, ${capture.code}, ${capture.min}, ${capture.max}, ${capture.count}, 1);`);
    }
    // The physical values it reads follow the timeline event's data.
    observe(entry, reaction.physical ?? []);
    if (reaction.timed) lines.push(`  api.recordTime(${entry});`);
    lines.push(`  api.reaction(${entry}, ${reaction.timelineEvent});`);
  }
  for (const { kind, type, min, max, count } of messageLayouts(game, [])) {
    lines.push(`  api.message(${kind}, ${type}, ${min}, ${max}, ${count});`);
  }
  lines.push('  api.install(function(event, phase) {', '    switch (event) {');
  for (const [index, operation] of game.operations.entries()) {
    lines.push(`    case ${index + 1}:`);
    const guards = operationPredicates(game, operation).filter(p => p.source !== "target");
    lines.push('      if (phase === 0) {');
    lines.push(`        return ${guards.map(bayouGuard).join(' && ') || 'true'};`, '      }');
    lines.push('      if (phase === 1) {');
    for (const action of operation.apply) lines.push(`        ${statement(action)}`);
    lines.push('      } else {');
    for (const action of operation.reconcile) lines.push(`        ${statement(action)}`);
    branch(operation.reconcileArms ?? []);
    lines.push('      }', '      return true;');
  }
  for (const [index, reaction] of reactions.entries()) {
    lines.push(`    case ${game.operations.length + index + 1}:`);
    const guards = reaction.predicates.map(code => game.predicates[code - 1]);
    lines.push('      if (phase === 0) return true;');
    lines.push(`      if (${guards.map(bayouGuard).join(' && ') || 'true'}) {`);
    for (const action of reaction.apply) lines.push(`        ${statement(action)}`);
    branch(reaction.arms ?? []);
    lines.push('      }', '      return true;');
  }
  lines.push('    default: return false;', '    }', '  });', '})(__mjaculusModules["tet-bayou"]);', '');
  return lines.join('\n');

  /** A branched action: the first arm whose guard holds, before any of it runs; none changes nothing. */
  function branch(arms: readonly RuleArm[]): void {
    for (const [index, arm] of arms.entries()) {
      const guards = arm.predicates.map(code => game.predicates[code - 1]);
      lines.push(`        ${index ? "else " : ""}if (${guards.map(bayouGuard).join(" && ") || "true"}) {`);
      for (const action of arm.apply) lines.push(`          ${statement(action)}`);
      lines.push("        }");
    }
  }

  /** An entry's recorded reads in word order, with a binding's tests of advertised values. */
  function observe(entry: number, captures: readonly Capture[]): void {
    for (const capture of captures.filter(item => item.observe).sort((a, b) => a.payloadWord! - b.payloadWord!)) {
      const { kind, code, range, where, of } = capture.observe!;
      lines.push(`  api.observe(${entry}, ${capture.code}, ${capture.min}, ${capture.max}, ${observations[kind]}, ${code}, 0, ${
        kind === "neighbor" ? range! : of ?? 0});`);
      for (const test of where ?? []) lines.push(`  api.where(${entry}, ${test.code}, ${test.min}, ${test.max});`);
    }
  }
}

/** Capture code of the timeline event number of a reaction in a game with a full root; timeline event data captures are numbered from 1. */
const eventNumberCapture = 0xffff;

/** A Bayou guard; `atMost` and data tests come from the root-class constructs of games with a full root. */
function bayouGuard(predicate: Predicate): string {
  return predicate.source === "atMost" || predicate.source === "capture" || predicate.source === "captureAtMost" ||
    predicate.source === "absent" || predicate.source === "heard" || predicate.source === "equal" ||
    predicate.source === "differs" || predicate.source === "container" ? partialGuard(predicate) : guard(predicate);
}

/**
 * Containers after the scalar fields: capacity, element bits, range, an array's fill and offset, then the kind (0 ring,
 * 1 stack, 2 array; tet/docs/state-layout.md#containers).
 */
function containerFields(game: GameModel, layout: Layout, lines: string[]): void {
  for (const [index, { capacity, bits, min, max, fill, kind }] of (game.containers ?? []).entries()) {
    lines.push(`  api.field([${capacity}, ${bits}, ${min}, ${max}, ${fill}, ${placed(layout, game.fields.length + index)[1]}], ${
      ["ring", "stack", "array"].indexOf(kind)});`);
  }
}

/** The width and offset of layout entry `index`. */
function placed(layout: Layout, index: number): readonly [number, number] {
  const entry = layout.entries[index];
  return [entry.width, entry.offset];
}

/**
 * The id exports a class's logic uses, `self` and `counterpart`, so that other logic keeps its bytes
 * (tet/docs/state-layout.md#device-ids-as-values).
 */
function ids(game: GameModel): string {
  const operands = [...game.predicates, ...ruleActions(game)];
  // A bit test is written once, as `n.bit`, which keeps the routing truck's many arms small in its package.
  const bits = game.predicates.some(item => item.test === "inBits" || item.test === "notInBits");
  return `${operands.some(item => item.self) ? ", self: api.self" : ""}${
    operands.some(item => item.counterpart) ? ", counterpart: api.counterpart" : ""}${
    bits ? ", bit: function (v, m) { return v < 32 && ((m >>> v) & 1) === 1; }" : ""}`;
}

/** The C++ `LvarKind` codes of `api.target` in ABI 2. */
const lvarKinds = { flag: 0, max: 1, counter: 2, keyed: 3 } as const;

/**
 * Which monotonic fields (targets, by index) this class keeps its own component words for: those it contributes to,
 * and its local Flag and GCounter fields, which have one writer and are their own only component. Each takes one
 * state word after the scalar fields, a KeyedCounter one per slot (tet/docs/partial-root-games.md#the-state-carrier).
 */
export function ownComponents(game: GameModel): number[] {
  const contributed = new Set([...ruleActions(game).filter(item => item.kind === "contribute").map(item => item.code),
    ...game.operations.flatMap(operation => operation.contribution ? [operation.contribution.code] : [])]);
  return game.targets.flatMap((target, index) =>
    contributed.has(index + 1) || target.scope !== "environment" ? [index] : []);
}

/**
 * The handler entries of a class's parts in transactions, after its events, rules and reactions, by transaction code:
 * the responder's rule (`api.respond`, always), then the initiator's `onSettled` and `onFailed` (`api.settled`,
 * `api.failed`), when declared. Their captures are the transaction's data; a responder's rule then the physical values
 * it reads.
 */
export function transactionRules(game: GameModel): { kind: "respond" | "settled" | "failed"; code: number; captures: Capture[];
  predicates: number[]; apply: Action[]; arms?: RuleArm[] }[] {
  return (game.transactions ?? []).flatMap(part => [
    ...part.respond ? [{ kind: "respond" as const, code: part.code, captures: [...part.data, ...part.respond.physical ?? []],
      predicates: part.respond.predicates, apply: part.respond.apply, arms: part.respond.arms }] : [],
    ...part.settled ? [{ kind: "settled" as const, code: part.code, captures: part.data, predicates: [], ...part.settled }] : [],
    ...part.failed ? [{ kind: "failed" as const, code: part.code, captures: part.data, predicates: [], ...part.failed }] : [],
  ]);
}

/** Every action the class's rules may run but its merges: each event's, request rule's, reaction's and transaction rule's. */
function ruleActions(game: GameModel): Action[] {
  return [...game.operations, ...[...game.requests ?? [], ...game.reactions ?? [], ...transactionRules(game)].flatMap(ruleArms)]
    .flatMap(item => item.apply);
}

/** Slots of a target: a KeyedCounter's key values, else one. */
export function targetSlots(target: Target): number {
  return target.kind === "keyed" ? target.max! - target.min! + 1 : 1;
}

/**
 * Executable logic of a partial-root runtime class (package ABI 2): its events, and as further handler entries the root
 * class's request rules or a device class's reactions. Besides the Bayou exports it calls `contribute`, `lvar`,
 * `request` and `pushTimelineEvent` from rules, and registers `rule`, `on`, `observe` and `message`; see
 * tet/docs/bayou-runtime.md#partial-root-runtime-exports. `requests` are the package's request types, which the root class
 * declares and any class may send.
 */
export function partialGameSource(game: GameModel, requests: readonly RootRequest[]): string {
  const timelineEvents = game.package?.timelineEvents ?? [];
  const rules = game.requests ?? [];
  const reactions = game.reactions ?? [];
  const timed = game.operations.some(operation => operation.timed) || reactions.some(reaction => reaction.timed);
  const parts = game.transactions ?? [];
  // Only a class that starts transactions has `start`, so that other classes' logic keeps its bytes.
  const starts = parts.some(part => part.role === "initiator");
  const clamps = addsClamped(ruleActions(game));
  const containers = game.containers ?? [];
  const lines = [
    '// Generated executable partial-root game (ABI 2). State, LVar components and validation remain native.',
    '(function(api) {',
    `  var n = { read: api.read, capture: api.capture, set: api.set, add: api.add, subtract: api.subtract, subtractClamped: api.subtractClamped${
      clamps ? ", addClamped: api.addClamped" : ""}${timed ? ", eventTime: api.eventTime" : ""}, contribute: api.contribute, lvar: api.lvar, request: api.request, pushTimelineEvent: api.pushTimelineEvent${
      starts ? ", start: api.start" : ""}${ids(game)} };`,
    `  api.configure(${!!game.classInfo}, ${game.classInfo?.code ?? 1}, 2);`,
  ];
  const layout = layoutOf(game, true);
  for (const [index, field] of game.fields.entries()) {
    lines.push(`  api.field(${JSON.stringify(definition(game, field, index, placed(layout, index)))});`);
  }
  containerFields(game, layout, lines);
  const ownList = ownComponents(game);
  const own = new Set(ownList);
  for (const [index, target] of game.targets.entries()) {
    const at = ownList.indexOf(index);
    // A component's width is one slot's; a KeyedCounter takes one a slot.
    const place = at < 0 ? [0, 0] as const
      : [targetWidth(target), placed(layout, game.fields.length + containers.length + at)[1]] as const;
    lines.push(`  api.target(${JSON.stringify(definition(game, target, index, place))}, ${lvarKinds[target.kind]}, ${
      target.kind === "keyed" ? target.min : 0}, ${targetSlots(target)}, ${own.has(index)});`);
  }
  // Physical fields by index, with their ranges: a polled value is clamped to its range before it is recorded.
  for (const [index, field] of (game.physical ?? []).entries()) lines.push(`  api.physical(${index}, ${field.min}, ${field.max});`);
  // Its parts in transactions, by code: role (1 initiator, 2 responder), failure mode (0 loss, 1 doubling), give-up
  // time and the counterpart's class index; its own field of each leg, whether it gives, the data word that gives its
  // amount (0: the literal) and whether it moves only as much as fits; the data's ranges.
  for (const part of parts) {
    const role = part.role === "initiator" ? 1 : 2;
    lines.push(`  api.transaction(${part.code}, ${role}, ${part.onPart === "loss" ? 0 : 1}, ${part.giveUpAfter}, ${part.counterpart});`);
    for (const leg of part.legs) {
      lines.push(`  api.leg(${part.code}, ${role}, ${leg.field}, ${leg.amount}, ${Number(leg.gives)}, ${leg.datum ?? 0}, ${Number(!!leg.upTo)});`);
    }
    for (const datum of part.data) lines.push(`  api.transactionData(${part.code}, ${role}, ${datum.min}, ${datum.max}, ${datum.count});`);
  }

  // Captures in record order: the device adapter's (and random draws) by name, then the device's reads; then the
  // time.
  const define = (entry: number, captures: readonly Capture[], timedEntry: boolean) => {
    for (const capture of captures.filter(item => !item.observe)) {
      lines.push(`  api.captureDefinition(${entry}, ${capture.code}, ${capture.min}, ${capture.max}, ${capture.count}, ${Number(capture.payloadWord !== undefined)});`);
    }
    const reads = captures.filter(item => item.observe).sort((a, b) => a.payloadWord! - b.payloadWord!);
    for (const capture of reads) {
      const { kind, code, slot, range, where, of } = capture.observe!;
      // A binding's range, or the capture a bound value or heard time belongs to, takes the literal slot's place.
      const literal = kind === "neighbor" ? range! : of ?? (slot && !slot.valueField ? slot.value : 0);
      lines.push(`  api.observe(${entry}, ${capture.code}, ${capture.min}, ${capture.max}, ${observations[kind]}, ${code}, ${
        slot?.valueField ?? 0}, ${literal});`);
      for (const test of where ?? []) lines.push(`  api.where(${entry}, ${test.code}, ${test.min}, ${test.max});`);
    }
    if (timedEntry) lines.push(`  api.recordTime(${entry});`);
  };
  const entries: { guards: Predicate[]; apply: Action[]; start?: Operation["start"] }[] = [];
  const guardsOf = (rule: RuleArm) => rule.predicates.map(index => game.predicates[index - 1]);
  /** A rule's handler entry, the last registered; a branched one's arms are handler codes after every entry's. */
  const branched: { entry: number; arms: RuleArm[] }[] = [];
  const addRule = (rule: RuleArm & { arms?: RuleArm[] }) => {
    entries.push({ guards: guardsOf(rule), apply: rule.apply });
    if (rule.arms) branched.push({ entry: entries.length, arms: rule.arms });
  };
  for (const operation of game.operations) {
    const entry = entries.length + 1;
    lines.push(`  api.event(${entry}, true, 0, 255, 0, 255, 0);`);
    define(entry, operation.captures ?? [], !!operation.timed);
    if (operation.due !== undefined) lines.push(`  api.schedule(${entry}, ${operation.due - 1});`);
    if (operation.encounter) lines.push(`  api.encounter(${entry}, ${operation.encounter === "enter" ? 1 : 2}, ${sourceRank(game, operation)});`);
    if (operation.next) lines.push(`  api.arm(${entry}, ${operation.next});`);
    if (operation.tick) lines.push(`  api.tick(${entry}, ${operation.tick.period}, ${operation.tick.maxMerge});`);
    // The stable form (an unguarded Flag raise or GCounter add) is an ordinary contribution here: there is no ledger.
    const contribution: Action[] = operation.contribution
      ? [{ code: operation.contribution.code, kind: "contribute", value: operation.contribution.value }] : [];
    entries.push({ guards: operationPredicates(game, operation), apply: [...contribution, ...operation.apply],
      ...(operation.start ? { start: operation.start } : {}) });
  }
  for (const rule of rules) {
    const entry = entries.length + 1;
    lines.push(`  api.rule(${entry}, ${rule.code});`);
    define(entry, rule.captures, false);
    addRule(rule);
  }
  for (const reaction of reactions) {
    const entry = entries.length + 1;
    lines.push(`  api.on(${entry}, ${reaction.timelineEvent});`);
    define(entry, [...timelineEvents.find(item => item.code === reaction.timelineEvent)!.data, ...reaction.physical ?? []],
      !!reaction.timed);
    addRule(reaction);
  }
  for (const rule of transactionRules(game)) {
    const entry = entries.length + 1;
    lines.push(`  api.${rule.kind}(${entry}, ${rule.code});`);
    define(entry, rule.captures, false);
    addRule(rule);
  }

  for (const { entry, arms } of branched) {
    lines.push(`  api.arm(${entry}, ${entries.length + 1}, ${arms.length});`);
    entries.push(...arms.map(arm => ({ guards: guardsOf(arm), apply: arm.apply })));
  }

  for (const { kind, type, min, max, count } of messageLayouts(game, requests)) {
    lines.push(`  api.message(${kind}, ${type}, ${min}, ${max}, ${count});`);
  }

  lines.push('  api.install(function(event, phase) {', '    switch (event) {');
  for (const [index, entry] of entries.entries()) {
    lines.push(`    case ${index + 1}:`);
    lines.push(`      if (phase === 0) return ${entry.guards.map(partialGuard).join(' && ') || 'true'};`);
    for (const action of entry.apply) lines.push(`      ${partialStatement(action)}`);
    // The transaction's legs move natively, after the action; its data follow in capture-name order.
    if (entry.start) {
      lines.push(`      n.start(${entry.start.code}, n.capture(${entry.start.owner}, 0), [${entry.start.args.map(operand).join(", ")}]);`);
    }
    lines.push('      return true;');
  }
  lines.push('    default: return false;', '    }', '  });', '})(__mjaculusModules["tet-bayou"]);', '');
  return lines.join('\n');
}

/**
 * The data layouts that `api.message` registers, by type, each one's data captures in capture-name order: the requests
 * a class sends (kind 0), and every timeline event of the package (kind 1), since a device decodes timeline events of every type
 * from the `0xc4` frames, which carry no data counts. A type without data registers one group of count 0.
 */

export function messageLayouts(game: GameModel, requests: readonly RootRequest[]):
  { kind: 0 | 1; type: number; min: number; max: number; count: number }[] {
  const actions = ruleActions(game);
  const timelineEvents = game.package?.timelineEvents ?? [];
  const sent = [...new Set(actions.filter(item => item.kind === "send").map(item => item.code))];
  const groups = (kind: 0 | 1, type: number, data: readonly Capture[]) => data.length
    ? data.map(({ min, max, count }) => ({ kind, type, min, max, count }))
    : [{ kind, type, min: 0, max: 0, count: 0 }];
  return [
    ...sent.sort((a, b) => a - b).flatMap(type => groups(0, type, requests.find(item => item.code === type)!.captures)),
    ...[...timelineEvents].sort((a, b) => a.code - b.code).flatMap(note => groups(1, note.code, note.data)),
  ];
}

const observations = {
  environment: 1, neighborhoodMax: 2, neighborhoodSum: 3, neighbor: 4, neighborValue: 5, heard: 6, physical: 7, global: 8,
} as const;

function slotOperand(slot: Operand | undefined): string {
  return slot ? operand(slot) : "0";
}

function partialGuard(predicate: Predicate): string {
  switch (predicate.source) {
    case "atMost": return `n.read(${predicate.code - 1}) <= ${operand(predicate)}`;
    case "capture": return `n.capture(${predicate.code}, 0) >= ${operand(predicate)}`;
    case "captureAtMost": return `n.capture(${predicate.code}, 0) <= ${operand(predicate)}`;
    case "absent": return `n.capture(${predicate.code}, 0) === 0`;
    // A device id field holds, or does not hold, an id (0: none); ids are only ever compared for equality.
    case "equal": return `n.read(${predicate.code - 1}) === ${operand(predicate)}`;
    case "differs": return `n.read(${predicate.code - 1}) !== ${operand(predicate)}`;
    // Heard within `value` ms of the event's recorded game time; the device never records a heard time after it.
    case "heard": return `n.eventTime() <= n.capture(${predicate.code}, 0) + ${predicate.value}`;
    // A threshold on a growing value stays true; a replaying device answers it with the largest value.
    case "lvar": return `n.lvar(${predicate.code - 1}, ${slotOperand(predicate.slot)}) >= ${operand(predicate)}`;
    case "target": throw Error("a ledger threshold has no partial-root runtime form");
    // A read past the container's size makes the native side refuse the guard, whatever the comparison gives.
    case "container": return predicate.test === "has" ? `n.read(${predicate.code - 1}, 3, ${operand(predicate)})`
      : predicate.test === "inBits" || predicate.test === "notInBits" ? bitTest(predicate)
      : `${containerRead(predicate.code, predicate.index)} ${comparisons[predicate.test as keyof typeof comparisons]} ${operand(predicate)}`;
    default: return guard(predicate);
  }
}

function partialStatement(action: Action): string {
  const data = () => `[${(action.args ?? []).map(operand).join(", ")}]`;
  switch (action.kind) {
    case "contribute": return `n.contribute(${action.code - 1}, ${slotOperand(action.slot)}, ${operand(action)});`;
    case "send": return `n.request(${action.code}, ${data()});`;
    case "push": return `n.pushTimelineEvent(${action.code}, ${data()});`;
    // set(container, value, op, at): append (0), pop (1), clear (2), set element `at` (3).
    case "append": return `n.set(${action.code - 1}, ${operand(action)}, 0);`;
    case "pop": case "clear": return `n.set(${action.code - 1}, 0, ${action.kind === "pop" ? 1 : 2});`;
    case "put": return `n.set(${action.code - 1}, ${operand(action)}, 3, ${action.index});`;
    default: return statement(action);
  }
}

function guard(predicate: Predicate): string {
  if (predicate.source === "time") return `n.eventTime() >= ${operand(predicate)}`;
  // Due: a time is pending and the event's recorded game time has reached it.
  if (predicate.source === "due") return `n.read(${predicate.code - 1}) >= 1 && n.eventTime() >= n.read(${predicate.code - 1})`;
  return `n.read(${predicate.code - 1}) >= ${operand(predicate)}`;
}

const comparisons = { has: "", atLeast: ">=", atMost: "<=", is: "===", isNot: "!==" } as const;

/** Whether bit `element` of the operand is 1 (`inBits`) or 0; no bit from 32 up is 1. */
function bitTest(predicate: Predicate): string {
  const element = containerRead(predicate.code, predicate.index);
  const set = `n.bit(${element}, ${operand(predicate)})`;
  return predicate.test === "inBits" ? set : `!${set}`;
}

/** Container `code` (1-based): element `position`, -1 its last, none its size; read(container, op, at). */
function containerRead(code: number, position: number | undefined): string {
  return `n.read(${code - 1}, ${position === undefined ? "0, 0" : position < 0 ? "2, 0" : `1, ${position}`})`;
}

function operand(item: Operand): string {
  if (item.container) return containerRead(item.container, item.position);
  if (item.valueField) return `n.read(${item.valueField - 1})`;
  if (item.capture) return `n.capture(${item.capture}, ${item.element ?? 0})`;
  if (item.self) return "n.self()";
  if (item.counterpart) return "n.counterpart()";
  return String(item.value);
}

/** Only logic that adds with a clamp has `addClamped`, so that other logic keeps its bytes. */
function addsClamped(actions: readonly Action[]): boolean {
  return actions.some(action => action.kind === "addClamped");
}

function statement(action: Action): string {
  // The runtime's add fails the action past u32, so a schedule beyond the clock never takes effect.
  if (action.kind === "schedule") return `n.set(${action.code - 1}, n.eventTime()); n.add(${action.code - 1}, ${operand(action)});`;
  if (containerActions.includes(action.kind)) return partialStatement(action);
  return `n.${action.kind}(${action.code - 1}, ${operand(action)});`;
}

// Declared scopes as the codes JsGame reads from n.field: local 1 through environment 4.
const scopeCodes = { local: 1, neighborhood: 2, global: 3, environment: 4 } as const;

// Metadata describes storage/setup only. There are deliberately no action opcodes.
// Bundle initializers carry the stable setup key. Environment fields are external
// in every class, the singleton included: the root resolves them once per session.
// The last word is the declared scope, which tells a device what to publish
// (tet/docs/publications.md); a field without one is local.
// Last, the value's width and offset in the class's state (tet/docs/state-layout.md); a monotonic field kept outside
// the state (a full root's ledger, another class's component) has width 0.
function definition(game: GameModel, field: Field | Target, index: number, place: readonly [number, number]): number[] {
  const init = field.initializer ?? { kind: "literal", value: "value" in field ? field.value : 0 };
  // A Max LVar has a declared range; a KeyedCounter's min and max are its key's, its slots, not its values.
  const ranged = !("kind" in field) || field.kind === "max";
  const min = ranged ? field.min ?? 0 : 0;
  const max = ranged ? field.max ?? 0xffff_ffff : field.kind === "flag" ? 1 : 0xffff_ffff;
  return [index, min, max, init.kind === "literal" ? 0 : init.kind === "random" ? 1 : 2,
    init.kind === "literal" ? init.value : init.kind === "random" ? init.min : init.key,
    init.kind === "random" ? init.max : 0,
    (field.ownerClass ?? 0) * 65536 + (field.fieldCode ?? index + 1),
    Number(field.scope === "environment" || (!!game.classInfo && field.ownerClass !== game.classInfo.code)),
    Number(field.section === "info"),
    // A neighborhood field no resident reads over the radio is built as local: its device never advertises it.
    scopeCodes[field.scope === "neighborhood" && "advertised" in field && field.advertised === false ? "local"
      : field.scope ?? "local"], ...place];
}

/**
 * An onEnter or onLeave event's place among its class's encounter events, from 0: in declaration order, and an
 * encounter's arms in their order. A neighbor's arrival tries its binding's arms in this order, and a guest's visit
 * its host's (tet/docs/guests.md#a-visit), while codes follow the build's internal keys.
 */
function sourceRank(game: GameModel, operation: Operation): number {
  const position = (item: Operation) =>
    [item.sourceNode?.getSourceFile().fileName ?? "", item.sourceNode?.getStart() ?? 0, item.arm ?? 0] as const;
  const before = (a: Operation, b: Operation) => {
    const [x, y] = [position(a), position(b)];
    return x[0] < y[0] || (x[0] === y[0] && (x[1] < y[1] || (x[1] === y[1] && x[2] < y[2])));
  };
  return game.operations.filter(item => item.encounter && before(item, operation)).length;
}
