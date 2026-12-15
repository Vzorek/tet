import { layoutOf, targetWidth, valueWidth, type Layout } from "./layout.js";
import { formatVersion } from "./format.js";
import { spentGuard } from "./spent-timers.js";
import { callbackEffects, statePartNames, sharedKinds, containerActions, operationPredicates, ruleArms, tableLine, type GameModel, type Action, type CallbackEffect, type Capture, type Operand, type Operation, type Predicate, type RecordPart, type Field, type RootRequest, type RuleArm, type Target } from "./game-model.js";

/**
 * Containers after the scalar fields: capacity, element bits, range, an array's fill and offset, then the kind (0 ring,
 * 1 stack, 2 array; docs/state.md).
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

/** The C++ `LvarKind` codes of `api.target` in logic of the format version. */
const lvarKinds = { flag: 0, max: 1, counter: 2 } as const;

/**
 * Which monotonic fields (targets, by index) this class keeps its own component words for: those it contributes to,
 * and, in a legacy single-object game, its own Flag and Sum fields, which have one writer. Each takes one
 * state word after the scalar fields, one a slot for the entries of a `keyed` or `indexed` value (docs/radio.md).
 */
export function ownComponents(game: GameModel): number[] {
  const contributed = new Set([...ruleActions(game).filter(item => item.kind === "contribute").map(item => item.code),
    ...game.operations.flatMap(operation => operation.contribution ? [operation.contribution.code] : [])]);
  // A JS callback's api may contribute to any of them (docs/screens.md), so its class holds every component.
  const callbacks = ruleActions(game).some(item => item.kind === "callback" && game.callbacks![item.code - 1].api);
  return game.targets.flatMap((target, index) =>
    callbacks || contributed.has(index + 1) || target.scope !== "environment" ? [index] : []);
}

/**
 * The handler entries of a class's parts in transactions, after its events, rules and reactions, by transaction code:
 * the responder's rule (`api.respond`, always) and its making of the answer (`api.respond` part 1, with one), then the
 * initiator's request and test of the answer (`api.settled`, part 1 or 2), when declared. Their captures are the
 * transaction's words: the data and the offer, then for the request and its test the answer; a
 * responder's rule then the physical values it reads.
 */
export function transactionRules(game: GameModel): { kind: "respond" | "answer" | "settled" | "check"; code: number;
  captures: Capture[]; predicates: number[]; apply: Action[]; arms?: RuleArm[]; reply?: Operand[]; late?: boolean;
  timed?: boolean }[] {
  return (game.transactions ?? []).flatMap(part => {
    const sent = [...part.data, ...part.offer ?? []];
    const all = [...sent, ...part.answer ?? []];
    return [
      // A response that starts a timer or stamps a log's time records the game time it accepted at.
      ...part.respond ? [{ kind: "respond" as const, code: part.code, captures: [...sent, ...part.respond.physical ?? []],
        predicates: part.respond.predicates, apply: part.respond.apply, arms: part.respond.arms,
        timed: [part.respond, ...part.respond.arms ?? []].some(rule => rule.apply.some(item =>
          item.kind === "schedule" || !!item.record?.some(entry => entry.time))) }] : [],
      ...part.reply ? [{ kind: "answer" as const, code: part.code, captures: sent, predicates: [], apply: [], reply: part.reply }] : [],
      ...part.settled ? [{ kind: "settled" as const, code: part.code, captures: all, predicates: [], ...part.settled }] : [],
      ...part.check ? [{ kind: "check" as const, code: part.code, captures: all, predicates: part.check.predicates, apply: [],
        late: part.check.late }] : [],
    ];
  });
}

/** Every action the class's rules may run but its merges: each event's, request rule's, reaction's and transaction rule's. */
function ruleActions(game: GameModel): Action[] {
  return [...game.operations, ...[...game.requests ?? [], ...game.reactions ?? [], ...transactionRules(game)].flatMap(ruleArms)]
    .flatMap(item => item.apply);
}

/** Slots of a target: one an entry of a `keyed` or `indexed` value, else one. */
export function targetSlots(target: Target): number {
  return target.slots ?? 1;
}

/**
 * Executable logic of a class (of the format version, `format.ts`): its events, and as further handler entries the root
 * class's request rules or a device class's reactions. It calls `contribute`, `lvar`,
 * `request` and `pushTimelineEvent` from rules, and registers `rule`, `on`, `observe` and `message`; see
 * docs/architecture.md. `requests` are the package's request types, which the root class
 * declares and any class may send.
 *
 * `fullRoot`: the class is of a game with a full root, where its callbacks contribute to no LVar from the root class
 * (`rootClass`) or from a reaction, as its DSL actions may not (game-compiler.ts `fullRootConstruct`).
 */
export function partialGameSource(game: GameModel, requests: readonly RootRequest[], fullRoot = false, rootClass = false): string {
  const timelineEvents = game.package?.timelineEvents ?? [];
  const rules = game.requests ?? [];
  const reactions = game.reactions ?? [];
  const parts = game.transactions ?? [];
  const containers = game.containers ?? [];
  const lines = [
    '// Generated executable partial-root game. State, LVar components and validation remain native.',
    '(function(api) {',
    '  var n = api;',
    `  api.configure(${!!game.classInfo}, ${game.classInfo?.code ?? 1}, ${formatVersion});`,
  ];
  const layout = layoutOf(game);
  for (const [index, field] of game.fields.entries()) {
    // A Flag is written whole (6): a transaction holds its raise back as a write, not an amount.
    lines.push(`  api.field(${JSON.stringify(definition(game, field, index, placed(layout, index)))}${field.codecKind === "flag" ? ", 6" : ""});`);
  }
  containerFields(game, layout, lines);
  const ownList = ownComponents(game);
  const own = new Set(ownList);
  for (const [index, target] of game.targets.entries()) {
    const at = ownList.indexOf(index);
    // A component's width is one slot's; an entry of a `keyed` or `indexed` value takes one a slot.
    const place = at < 0 ? [0, 0] as const
      : [targetWidth(target), placed(layout, game.fields.length + containers.length + at)[1]] as const;
    lines.push(`  api.target(${JSON.stringify(definition(game, target, index, place))}, ${lvarKinds[target.kind]}, ${targetSlots(target)}, ${own.has(index)});`);
  }
  // The package's shared values, by slot; a guest has none.
  for (const { kind, value, min, max } of game.guest ? [] : game.package?.shared ?? []) {
    lines.push(`  api.field([${sharedKinds.indexOf(kind)}, ${value}, ${min}, ${max}], 3);`);
  }
  // The values of devices that `all` reads, then its counts of them, whose slots follow the shared values'.
  const devices = game.guest ? undefined : game.package?.devices;
  for (const { cls, index, min, max } of devices?.fields ?? []) lines.push(`  api.field([${cls}, ${index}, ${min}, ${max}], 4);`);
  for (const { of, cls, field, where } of devices?.counts ?? []) {
    const bounds = where.map(bound => `, ${bound.field}, ${bound.min}, ${bound.max}`).join("");
    lines.push(`  api.field([${countKinds.indexOf(of)}, ${cls}, ${field}, ${where.length}${bounds}], 5);`);
  }
  // Physical fields by index, with their ranges: a polled value is clamped to its range before it is recorded.
  for (const [index, field] of (game.physical ?? []).entries()) lines.push(`  api.physical(${index}, ${field.min}, ${field.max});`);
  // Its parts in transactions, by code: role (1 initiator, 2 responder), failure mode (0 assumeFailed, 1 assumeSucceeded, plus 2 when
  // the response writes), give-up time and the counterpart's class index; the data's ranges.
  for (const part of parts) {
    const role = part.role === "initiator" ? 1 : 2;
    // Its name for the render of a failed trade, the event that starts it: only where a render is told of one, on the
    // initiator's side of a class that is not a guest (a guest has no screen). Every byte of the logic counts against
    // the device's memory.
    const named = part.role === "initiator" && !game.guest;
    // The mode's bit 1: the response writes, so the responder holds its part back until the initiator confirms.
    const mode = (part.onPart === "assumeFailed" ? 0 : 1) | (part.writes ? 2 : 0);
    lines.push(`  api.transaction(${part.code}, ${role}, ${mode}, ${part.giveUpAfter}, ${part.counterpart}` +
      `${named ? `, ${JSON.stringify(part.name.slice(part.name.indexOf(".") + 1))}` : ""});`);
    for (const datum of part.data) lines.push(`  api.transactionData(${part.code}, ${role}, ${datum.min}, ${datum.max}, ${datum.count});`);
    // Its messages' entries, offer (1) then answer (2): the range, and the field its sender passes on (its index + 1).
    for (const [message, list] of [[1, part.offer ?? []], [2, part.answer ?? []]] as const) {
      for (const entry of list) {
        lines.push(`  api.transactionData(${part.code}, ${role}, ${entry.min}, ${entry.max}, 1, ${message}, ${entry.passOn ?? 0});`);
      }
    }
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
      // The range of a binding or an aggregate, or the capture a bound value or heard time belongs to, takes the literal
      // slot's place.
      const literal = range ?? of ?? (slot && !slot.valueField ? slot.value : 0);
      lines.push(`  api.observe(${entry}, ${capture.code}, ${capture.min}, ${capture.max}, ${observations[kind]}, ${code}, ${
        slot?.valueField ?? 0}, ${literal});`);
      for (const test of where ?? []) lines.push(`  api.where(${entry}, ${test.code}, ${test.min}, ${test.max});`);
    }
    if (timedEntry) lines.push(`  api.recordTime(${entry});`);
  };
  const entries: { guards: Predicate[]; also?: string[]; apply: Action[]; start?: Operation["start"]; mode?: number; post?: Predicate[];
    reply?: { code: number; args: Operand[] } }[] = [];
  const guardsOf = (rule: RuleArm) => rule.predicates.map(index => game.predicates[index - 1]);
  /** A rule's handler entry, the last registered; a branched one's arms are handler codes after every entry's. */
  const branched: { entry: number; arms: RuleArm[]; mode: number }[] = [];
  const addRule = (rule: RuleArm & { arms?: RuleArm[] }, mode = 0) => {
    entries.push({ guards: guardsOf(rule), apply: rule.apply, mode });
    if (rule.arms) branched.push({ entry: entries.length, arms: rule.arms, mode });
  };
  for (const operation of game.operations) {
    const entry = entries.length + 1;
    lines.push(`  api.event(${entry}, true, 0, 255, 0, 255, 0);`);
    define(entry, operation.captures ?? [], !!operation.timed);
    if (operation.due !== undefined) lines.push(`  api.schedule(${entry}, ${operation.due - 1});`);
    if (operation.encounter) lines.push(`  api.encounter(${entry}, ${operation.encounter === "enter" ? 1 : 2}, ${sourceRank(game, operation)});`);
    if (operation.next) lines.push(`  api.arm(${entry}, ${operation.next});`);
    if (operation.tick) lines.push(`  api.tick(${entry}, ${operation.tick.period}, ${operation.tick.maxMerge});`);
    // The stable form (an unguarded Flag raise or Sum add) is an ordinary contribution here: there is no ledger.
    const contribution: Action[] = operation.contribution
      ? [{ code: operation.contribution.code, kind: "contribute", value: operation.contribution.value }] : [];
    if (operation.schedule !== undefined) lines.push(`  api.step(${entry}, ${operation.schedule});`);
    if (operation.param) {
      lines.push(`  api.param(${entry}, ${operation.param.timelineEvent}, [${JSON.stringify(operation.param.name)}, ${operation.param.value}]);`);
    }
    entries.push({ guards: operationPredicates(game, operation), apply: [...contribution, ...operation.apply],
      ...(operation.spends ? { also: spentGuard(game, operation, operand, item => partialGuard(item, game)) } : {}),
      ...(operation.post ? { post: operation.post.map(index => game.predicates[index - 1]) } : {}),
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
    addRule(reaction, fullRoot ? noLvarMode : 0);
  }
  for (const rule of transactionRules(game)) {
    const entry = entries.length + 1;
    // Two exports for the four parts: the responder's rule and answer, the initiator's action and test (1, late 2).
    const part = { respond: "respond", answer: "respond", settled: "settled", check: "settled" }[rule.kind];
    const which = rule.kind === "answer" ? ", 1" : rule.kind === "check" ? `, ${rule.late ? 2 : 1}` : "";
    lines.push(`  api.${part}(${entry}, ${rule.code}${which});`);
    define(entry, rule.captures, !!rule.timed);
    addRule(rule, transactionMode);
    if (rule.reply) entries[entry - 1].reply = { code: rule.code, args: rule.reply };
  }

  for (const { entry, arms, mode } of branched) {
    lines.push(`  api.arm(${entry}, ${entries.length + 1}, ${arms.length});`);
    entries.push(...arms.map(arm => ({ guards: guardsOf(arm), apply: arm.apply, mode })));
  }
  // The events' merges, also after every entry's.
  for (const [index, { merge }] of game.operations.entries()) {
    if (!merge) continue;
    entries.push({ guards: [], apply: merge.apply });
    lines.push(`  api.merge(${index + 1}, ${entries.length}, ${merge.application});`);
  }

  for (const { kind, type, min, max, count } of messageLayouts(game, requests)) {
    lines.push(`  api.message(${kind}, ${type}, ${min}, ${max}, ${count});`);
  }
  // Each lasting timeline event: its end's type, and where its data hold its length (docs/sessions.md#lasting-events).
  for (const note of timelineEvents.filter(item => item.end !== undefined)) {
    const { offset, width } = dataPlace(note.data, "length");
    lines.push(`  api.lasting(${note.code}, ${note.end}, ${offset}, ${width});`);
  }

  lines.push(...bitFunction(game), arithmeticPlace, ...callbackScope(game));
  lines.push(`  api.install(function(event, phase) {`, '    switch (event) {');
  for (const [index, entry] of entries.entries()) {
    lines.push(`    case ${index + 1}:`);
    const mode = entry.mode ?? 0;
    lines.push(`      if (phase === 0) return ${
      [...entry.guards.map(item => partialGuard(item, game, mode)), ...entry.also ?? []].join(' && ') || 'true'};`);
    for (const action of entry.apply) lines.push(`      ${partialStatement(action, game, mode)}`);
    // A postcondition, on the shared values as the action leaves them.
    for (const test of entry.post ?? []) lines.push(`      n.read(${test.code - 1}, ${test.test === "atMost" ? 9 : 8}, ${operand(test)});`);
    // The transaction's data follow in capture-name order. A field among them is as the rule left it, which is what the
    // request reads too (n.read(field, 6)).
    // A message's entry that is a test is 1 when it holds.
    const datum = (item: Operand) => item.holds ? `((${item.holds.map(index => partialGuard(game.predicates[index - 1], game, mode)).join(" && ") || "true"}) ? 1 : 0)`
      : item.valueField ? `n.read(${item.valueField - 1}, 6)` : operand(item);
    if (entry.start) {
      lines.push(`      n.start(${entry.start.code}, n.capture(${entry.start.owner}, 0), [${entry.start.args.map(datum).join(", ")}]);`);
    }
    // A responder's answer, made from its fields and the offer.
    if (entry.reply) lines.push(`      n.reply(${entry.reply.code}, [${entry.reply.args.map(datum).join(", ")}]);`);
    lines.push('      return true;');
  }
  lines.push('    default: return false;', '    }', installEnd(game, !(fullRoot && rootClass), true), '})(__mjaculusModules["tet-bayou"]);', '');
  // The arithmetic's functions, only where the class's code computes (its own rules, or a transaction's message it makes).
  const computes = lines.some(line => /__(s|div|mod|w)\(/.test(line));
  return lines.filter(line => line !== arithmeticPlace || computes).flatMap(line => line === arithmeticPlace ? arithmeticFunctions : [line]).join('\n');
}

/**
 * The data layouts that `api.message` registers, by type, each one's data captures in capture-name order: the requests
 * a class sends (kind 0), and every timeline event of the package (kind 1), since a device decodes timeline events of every type
 * from the `0xc4` frames, which carry no data counts. A type without data registers one group of count 0.
 */

export function messageLayouts(game: GameModel, requests: readonly RootRequest[]):
  { kind: 0 | 1; type: number; min: number; max: number; count: number }[] {
  const actions = ruleActions(game);
  const sends = callbackEffects(game, actions).filter(item => item.kind === "send");
  const timelineEvents = game.package?.timelineEvents ?? [];
  const sent = [...new Set([...actions.filter(item => item.kind === "send"), ...sends].map(item => item.code))];
  const groups = (kind: 0 | 1, type: number, data: readonly Capture[]) => data.length
    ? data.map(({ min, max, count }) => ({ kind, type, min, max, count }))
    : [{ kind, type, min: 0, max: 0, count: 0 }];
  return [
    ...sent.sort((a, b) => a - b).flatMap(type => groups(0, type, requests.find(item => item.code === type)!.captures)),
    ...[...timelineEvents].sort((a, b) => a.code - b.code).flatMap(note => groups(1, note.code, note.data)),
  ];
}

/** Where datum `name` is in a timeline event's data bytes: after those before it by name, each at its width. */
export function dataPlace(data: readonly Capture[], name: string): { offset: number; width: number } {
  let offset = 0;
  for (const item of data) {
    if (item.name === name) return { offset, width: valueWidth(item.max) };
    offset += item.count * valueWidth(item.max);
  }
  throw new Error(`no datum ${name}`);
}

/** What a count of devices works out, in the order of the C++ `shared::Count::Of`. */
const countKinds = ["count", "sum", "max", "min"] as const;

const observations = {
  environment: 1, neighborhoodMax: 2, neighborhoodSum: 3, neighbor: 4, neighborValue: 5, heard: 6, physical: 7, global: 8,
  neighborhoodCount: 9,
} as const;

/** The shared value a guard or action is on: an entry the run picks adds its index to the first entry's. */
function sharedSlot(item: Predicate | Action): string {
  return item.slot ? `${item.code - 1} + ${operand(item.slot)}` : `${item.code - 1}`;
}

function slotOperand(slot: Operand | undefined): string {
  return slot ? operand(slot) : "0";
}

function partialGuard(predicate: Predicate, game: GameModel, mode = 0): string {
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
    // Not that it fails: in replay it reads NaN, and a guard that held still does.
    // With the bound, one that a precondition makes: the root checks it again.
    case "shared": return `!(n.read(${sharedSlot(predicate)}, ${predicate.test === "atMost" ? 7 : 5}${predicate.condition ? `, ${operand(predicate)}` : ""}) ${predicate.test === "atMost" ? ">" : "<"} ${operand(predicate)})`;
    // How many of the lasting timeline events underway pass the data tests: a device's from what it applied, the root's
    // from its timeline.
    case "active": return `n.active(${predicate.code}, [${(predicate.where ?? []).map(test => `${test.offset}, ${test.width}, ${operand(test)}`)
      .join(", ")}]) ${predicate.test === "atMost" ? "=== 0" : "> 0"}`;
    case "target": throw Error("a ledger threshold has no partial-root runtime form");
    // A read past the container's size makes the native side refuse the guard, whatever the comparison gives.
    case "container": return predicate.test === "has" ? `n.read(${predicate.code - 1}, 3, ${operand(predicate)})`
      : predicate.test === "inBits" || predicate.test === "notInBits" ? bitTest(predicate)
      : `${containerRead(predicate.code, predicate.index, predicate.part)} ${comparisons[predicate.test as keyof typeof comparisons]} ${operand(predicate)}`;
    default: return guard(predicate, game, mode);
  }
}

function partialStatement(action: Action, game: GameModel, mode = 0): string {
  const data = () => `[${(action.args ?? []).map(operand).join(", ")}]`;
  switch (action.kind) {
    case "contribute": return `n.contribute(${action.code - 1}, ${slotOperand(action.slot)}, ${operand(action)});`;
    // set(slot, amount, op): add (4), subtract (5).
    case "share": return `n.set(${sharedSlot(action)}, ${operand(action)}, ${action.subtract ? 5 : 4});`;
    case "send": return `n.request(${action.code}, ${data()});`;
    case "push": return `n.pushTimelineEvent(${action.code}, ${data()});`;
    // set(container, value, op, at): append (0), pop (1), clear (2), set element `at` (3).
    case "append": return `n.set(${action.code - 1}, ${action.record ? packed(action) : operand(action)}, 0);`;
    case "pop": case "clear": return `n.set(${action.code - 1}, 0, ${action.kind === "pop" ? 1 : 2});`;
    case "put": return `n.set(${action.code - 1}, ${operand(action)}, 3, ${action.index});`;
    default: return statement(action, game, mode);
  }
}

function guard(predicate: Predicate, game: GameModel, mode = 0): string {
  if (predicate.source === "callback") return callbackCall(game, predicate.code, mode | guardMode);
  if (predicate.source === "time") return `n.eventTime() >= ${operand(predicate)}`;
  // Due: a time is pending and the event's recorded game time has reached it.
  if (predicate.source === "due") return `n.read(${predicate.code - 1}) >= 1 && n.eventTime() >= n.read(${predicate.code - 1})`;
  return `n.read(${predicate.code - 1}) >= ${operand(predicate)}`;
}

const comparisons = { has: "", atLeast: ">=", atMost: "<=", is: "===", isNot: "!==" } as const;

/** The function of a bit test, written once, which keeps the routing truck's many arms small in its package. */
/** The writes `__w` makes, by its first argument. */
const writeKinds = ["set", "add", "subtract", "addClamped", "subtractClamped"];

/**
 * A computed number (docs/rules.md#arithmetic), as JS computes it in a double: exact for integers up to 2^53, which no
 * field of u32 reaches but by `times`; past ±2^63 it stops there (`__s`). Division truncates toward zero, as in C, and
 * division and `mod` by 0 are 0.
 */
function arithmetic({ op, args }: NonNullable<Operand["arith"]>): string {
  const [a, b, c] = args.map(operand);
  switch (op) {
    case "plus": return `__s(${a} + ${b})`;
    case "minus": return `__s(${a} - ${b})`;
    case "times": return `__s(${a} * ${b})`;
    case "div": return `__div(${a}, ${b})`;
    case "mod": return `__mod(${a}, ${b})`;
    case "least": return `Math.min(${a}, ${b})`;
    case "most": return `Math.max(${a}, ${b})`;
    case "clamp": return `Math.max(${b}, Math.min(${a}, ${c}))`;
  }
}

/**
 * The arithmetic's functions, only in a class whose rules compute (docs/architecture.md#only-what-a-game-uses). `__w`
 * writes a computed number to a number field by the field's own rules: a negative `add` takes, a negative `subtract`
 * gives, a `set` below 0 is below the minimum (a 0 then one less), and a number past u32 is past the maximum.
 */
const arithmeticPlace = "  // arithmetic";
const arithmeticFunctions = [
    "  function __s(x) { return x > 9223372036854775807 ? 9223372036854775807 : x < -9223372036854775808 ? -9223372036854775808 : x; }",
    "  function __div(a, b) { if (b === 0) return 0; var q = a / b; return __s(q < 0 ? Math.ceil(q) : Math.floor(q)); }",
    "  function __mod(a, b) { return b === 0 ? 0 : a % b; }",
    "  function __w(k, f, v) {",
    "    if (k === 0) { if (v < 0) { n.set(f, 0); n.subtract(f, 1); } else n.set(f, Math.min(v, 9007199254740992)); return; }",
    "    if (v < 0) { v = -v; k = k === 1 ? 2 : k === 2 ? 1 : k === 3 ? 4 : 3; }",
    "    v = Math.min(v, 4294967295);",
    "    if (k === 1) n.add(f, v); else if (k === 2) n.subtract(f, v); else if (k === 3) n.addClamped(f, v); else n.subtractClamped(f, v);",
    "  }",
];

function bitFunction(game: GameModel): string[] {
  return game.predicates.some(item => item.test === "inBits" || item.test === "notInBits")
    ? ["  function bit(v, m) { return v < 32 && ((m >>> v) & 1) === 1; }"] : [];
}

/** Whether bit `element` of the operand is 1 (`inBits`) or 0; no bit from 32 up is 1. */
function bitTest(predicate: Predicate): string {
  const element = containerRead(predicate.code, predicate.index, predicate.part);
  const set = `bit(${element}, ${operand(predicate)})`;
  return predicate.test === "inBits" ? set : `!${set}`;
}

/**
 * Container `code` (1-based): element `position`, -1 its last, none its size; read(container, op, at). Of a `log`, one
 * field of the element's record, by shift and mask, unsigned.
 */
function containerRead(code: number, position: number | undefined, part?: RecordPart): string {
  const read = `n.read(${code - 1}, ${position === undefined ? "0, 0" : position < 0 ? "2, 0" : `1, ${position}`})`;
  // JS's `&` gives an int32: a field of all 32 bits is only shifted, which reads it unsigned.
  if (part?.bits === 32) return `(${read} >>> ${part.shift})`;
  return part ? `((${read} >>> ${part.shift}) & ${2 ** part.bits - 1})` : read;
}

/**
 * A `log` record as its element: each field's value times 2 to its shift, which the build bounded to its bits; a `time`
 * field the event's game time in seconds, at most its max.
 */
function packed(action: Action): string {
  let given = 0;
  const terms = action.record!.map(part => {
    const value = part.time ? `Math.min(${part.max}, Math.floor(n.eventTime() / 1000))` : operand(action.args![given++]);
    return value === "0" ? "" : part.shift ? `${value} * ${2 ** part.shift}` : value;
  }).filter(Boolean);
  return terms.join(" + ") || "0";
}

function operand(item: Operand): string {
  if (item.arith) return arithmetic(item.arith);
  if (item.container) return containerRead(item.container, item.position, item.part);
  if (item.valueField) return `n.read(${item.valueField - 1})`;
  if (item.capture) return `n.capture(${item.capture}, ${item.element ?? 0})`;
  if (item.self) return "n.self()";
  if (item.counterpart) return "n.counterpart()";
  return String(item.value);
}

/**
 * The JS callbacks (docs/screens.md), each called with the parts of the class's state and of the
 * event it names.
 */
function callbackCall(game: GameModel, code: number, mode = 0): string {
  const callback = game.callbacks![code - 1];
  return `__call(${mode | (callback.root ? rootMode : 0)}, ${code - 1}, ${callback.slot})`;
}

/**
 * What a callback may not write where it runs, as `__call`'s mode: a transaction's rules write no global field,
 * a guard writes nothing, and a reaction under a full root contributes to no LVar (`fullRootConstruct`).
 * `rootMode`: the root runs it, which records the LVars it reads.
 */
const transactionMode = 1, guardMode = 2, noLvarMode = 4, rootMode = 8;

/** What a member of a callback's state is, as the bits below its index; a number field has none (`JsGame::callback_load`). */
const memberKinds = { truth: 1, lvar: 2, container: 4, literal: 6, count: 8 } as const;

/**
 * A class's callbacks, bundled, in a scope where the built-ins that differ between devices are undefined and `Math` has
 * no `random`; then `__call`, which calls one with the argument the runtime makes it, and has the runtime write back
 * what it changed (`JsGame::callback_load`, `callback_store`). Without callbacks, nothing.
 */
function callbackScope(game: GameModel): string[] {
  if (!game.callbacks?.length) return [];
  return [
    '  // JS callbacks.',
    '  var __cb = (function (Math, Date, performance, globalThis, Function) {',
    '    var list = [];',
    '    function __tetRegister(f) { list.push(f); }',
    ...game.callbackCode!.trimEnd().split("\n").map(line => line ? `    ${line}` : line),
    '    return list;',
    // Math, with `random` hidden: inheriting the members costs no memory, where copying them took 1.8 KiB.
    '  })((function (o) { o.random = undefined; return o; })(Object.create(Math)));',
    // A guard's result is a boolean.
    '  function __call(mode, callback, i) {',
    '    var o = n.load(mode, callback), r = __cb[i](o);',
    '    n.store(o, mode, callback);',
    `    return mode & ${guardMode} ? !!r : r;`,
    '  }',
  ];
}

/**
 * The end of `api.install`, with what the runtime needs to know of the class's callbacks, as text: `JsGame::m_callbacks`
 * has its format. Text, because a structure made by the logic would take several times the memory of a device's engine.
 */
function installEnd(game: GameModel, lvarWrites: boolean, lvarReads = false): string {
  const callbacks = game.callbacks ?? [];
  if (!callbacks.length) return "  });";
  const lines: (string | number)[][] = [];
  const own = new Set(ownComponents(game));
  for (const part of statePartNames) {
    if (!callbacks.some(item => item.parts.includes(part))) continue;
    const members: (string | number)[] = [];
    for (const [index, field] of game.fields.entries()) {
      // A scheduled event's due time is the runtime's, not the author's.
      if (field.name.includes("__") || (field.section === "params" ? "params" : field.scope) !== part) continue;
      members.push(field.name, index * memberKinds.count + (field.codecKind === "flag" ? memberKinds.truth : 0));
    }
    // The class's own LVars, where a callback may contribute. One every device shares is the api's: on a device its value
    // is not recorded, so a callback that read it would not replay alike. A game with a full root keeps its LVars in the
    // stable ledger, which none reaches.
    for (const [index, target] of game.targets.entries()) {
      if (!lvarWrites || target.scope !== part || !own.has(index)) continue;
      members.push(target.name, index * memberKinds.count + memberKinds.lvar + (target.kind === "flag" ? memberKinds.truth : 0));
    }
    // A param the build fixes is no field: its value stands in the table.
    if (part === "params") for (const { name, value } of game.literals ?? []) members.push(name, memberKinds.literal, value);
    if (part === "local") for (const [index, container] of (game.containers ?? []).entries()) {
      members.push(container.name, index * memberKinds.count + memberKinds.container);
    }
    lines.push(["m", part, ...members]);
  }
  const shared = game.targets.flatMap((target, index) => lvarReads && target.scope === "environment"
    ? [target.name, index, Number(lvarWrites)] : []);
  if (shared.length) lines.push(["s", ...shared]);
  // Each distinct list of what an api may do once, as many callbacks may do the same.
  const effects = callbacks.map(item => item.api ? tableLine(["e", ...item.effects!.flatMap(effectWords)]) : "");
  const lists = [...new Set(effects.filter(Boolean))];
  const table = [...lines.map(tableLine), ...lists.map(list => list === "e" ? "e\t" : list), ...callbacks.map((item, index) => tableLine(["c",
    item.parts.filter(part => part !== "api").join(","), effects[index] ? lists.indexOf(effects[index]) : "-",
    ...item.captures.flatMap(capture => [capture.name, capture.code, capture.count, Number(!!capture.list)])]))];
  return `  }, ${JSON.stringify(table.join("\n"))});`;
}

/** An effect of a callback: what, its name and code, then its data's shape. */
function effectWords(effect: CallbackEffect): (string | number)[] {
  if (!("data" in effect)) return [effect.kind, effect.name, effect.code - 1, 0];
  return [effect.kind, effect.name, effect.code, effect.data.length,
    ...effect.data.flatMap(item => [item.name, item.min, item.max, item.count, Number(!!item.list)])];
}

function statement(action: Action, game: GameModel, mode = 0): string {
  if (action.kind === "callback") return `${callbackCall(game, action.code, mode)};`;
  // The runtime's add fails the action past u32, so a schedule beyond the clock never takes effect.
  if (action.kind === "schedule") return `n.set(${action.code - 1}, n.eventTime()); n.add(${action.code - 1}, ${operand(action)});`;
  if (containerActions.includes(action.kind)) return partialStatement(action, game, mode);
  // A runtime param: set(field, value, 6).
  if (action.kind === "set" && game.fields[action.code - 1].runtime) return `n.set(${action.code - 1}, ${operand(action)}, 6);`;
  // A computed number may be negative or past u32: the field's write decides (docs/rules.md#arithmetic).
  if (action.arith) return `__w(${writeKinds.indexOf(action.kind)}, ${action.code - 1}, ${operand(action)});`;
  return `n.${action.kind}(${action.code - 1}, ${operand(action)});`;
}

// Declared scopes as the codes JsGame reads from n.field: local 1 through environment 4.
const scopeCodes = { local: 1, neighborhood: 2, global: 3, environment: 4 } as const;

// Metadata describes storage/setup only. There are deliberately no action opcodes.
// Bundle initializers carry the stable setup key. Environment fields are external
// in every class, the game included: the root resolves them once per session.
// The last word is the declared scope, which tells a device what to publish
// (docs/full-root.md); a field without one is local.
// Last, the value's width and offset in the class's state (docs/storage.md); a monotonic field kept outside
// the state (a full root's ledger, another class's component) has width 0.
function definition(game: GameModel, field: Field | Target, index: number, place: readonly [number, number]): number[] {
  const init = field.initializer ?? { kind: "literal", value: "value" in field ? field.value : 0 };
  // A Max LVar has a declared range.
  const ranged = !("kind" in field) || field.kind === "max";
  const min = ranged ? field.min ?? 0 : 0;
  const max = ranged ? field.max ?? 0xffff_ffff : field.kind === "flag" ? 1 : 0xffff_ffff;
  return [index, min, max, init.kind === "literal" ? 0 : init.kind === "random" ? 1 : 2,
    init.kind === "literal" ? init.value : init.kind === "random" ? init.min : init.key,
    init.kind === "random" ? init.max : 0,
    (field.ownerClass ?? 0) * 65536 + (field.fieldCode ?? index + 1),
    Number(field.scope === "environment" || (!!game.classInfo && field.ownerClass !== game.classInfo.code)),
    Number(field.section === "params"),
    // A neighborhood field no resident reads over the radio is built as local: its device never advertises it.
    scopeCodes[field.scope === "neighborhood" && "advertised" in field && field.advertised === false ? "local"
      : field.scope ?? "local"], ...place];
}

/**
 * An onEnter or onLeave event's place among its class's encounter events, from 0: in declaration order, and an
 * encounter's arms in their order. A neighbor's arrival tries its binding's arms in this order, and a guest's visit
 * its host's (docs/cards.md), while codes follow the build's internal keys.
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
