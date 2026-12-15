import { operationPredicates, ruleArms, type Action, type Container, type Field, type GameModel, type Operand, type Operation, type Predicate } from "./game-model.js";

// The tests of the events that spend a refused timer (docs/rules.md#timers, `Operation.spends`), as the JS of their
// guards. A refusal for a reason that passes is not one: what open transactions hold back, the pause, a full outbox.

/** How an operand reads in the generated logic (`operand` in `runtime-game.ts`). */
export type Reading = (item: Operand) => string;

/** Every operand in `item`, itself and those it is computed from. */
function operandsIn(item: Operand): Operand[] {
  return [item, ...(item.arith?.args ?? []).flatMap(operandsIn)];
}

/** The sources of tests that read a scalar field, whose code is the test's. */
const fieldSources: readonly string[] = ["field", "atMost", "equal", "differs", "due"];

const isDeviceOrFlag = (field: Field | undefined) => field?.codecKind === "flag" || field?.codecKind === "device";

/**
 * That no response this class holds back may yet change how the arms `tests` (each a conjunction) test: such a test is
 * undecided, and the timer waits. A field is as it would be with the parts settled. A container has no such read: the
 * arms that test one must fail, which the runtime then asks of every outcome; an arm that also tests what is not the
 * class's own state is not asked, as a replay could not answer.
 */
export function undecided(game: GameModel, tests: readonly (readonly Predicate[])[], guardOf: (predicate: Predicate) => string): string[] {
  const held = (game.transactions ?? []).filter(part => part.role === "responder" && part.writes && part.respond)
    .flatMap(part => ruleArms(part.respond!).flatMap(arm => arm.apply));
  if (!held.length) return [];
  const callback = held.some(item => item.kind === "callback");
  const containers = new Set(held.filter(item => ["append", "pop", "clear", "put"].includes(item.kind)).map(item => item.code));
  const writes = new Set(held.filter(item => ["set", "schedule"].includes(item.kind)).map(item => item.code));
  // Amounts are tested as they are: their reservation keeps them (docs/rules.md#transactions).
  const unsettled = (code: number) => {
    const field = game.fields[code - 1];
    return !!field && field.section === "state" && (isDeviceOrFlag(field) || field.name.endsWith("__due")) && (callback || writes.has(code));
  };
  const reads = (list: readonly Predicate[]) => list.flatMap(item => [...fieldSources.includes(item.source) && item.source !== "due" ? [item.code] : [],
    ...operandsIn(item as Operand).flatMap(part => part.valueField ? [part.valueField] : [])]);
  const reading = (item: Predicate) => [...item.source === "container" ? [item.code] : [],
    ...operandsIn(item as Operand).flatMap(part => part.container ? [part.container] : [])];
  const own = (item: Predicate) => [...fieldSources, "container", "time"].includes(item.source) && operandsIn(item as Operand).every(part => part.capture === undefined);
  const container = (code: number) => callback || containers.has(code);
  return [
    ...[...new Set(tests.flatMap(reads))].filter(unsettled).sort((a, b) => a - b).map(code => `n.read(${code - 1}) === n.read(${code - 1}, 6)`),
    // A read past a container's size makes the guard invalid; the last read asks that and makes it valid again.
    ...tests.filter(list => list.some(item => reading(item).some(container)) && list.every(own)).map(list =>
      `!((${list.map(guardOf).join(" && ")} ? 1 : 0) & n.read(${list.flatMap(reading)[0] - 1}, 4))`),
  ];
}

/**
 * That the action of `operation`, whose condition holds, cannot be made for a reason of the game: it appends to a full
 * stack, pops an empty list or reads past a list's size, or the request of the transaction it starts passes a field's
 * limit (docs/rules.md). Undefined when it always can, or when what it does is not known here: a JS callback's writes, a
 * postcondition. `read` gives an operand's JS.
 */
export function misfit(game: GameModel, operation: Operation, read: Reading = () => "0"): string | undefined {
  const tests: string[] = [];
  const sizes = new Map<number, string>();
  const size = (code: number) => sizes.get(code) ?? `n.read(${code - 1}, 0, 0)`;
  const settled = operation.start && game.transactions?.find(item => item.role === "initiator" && item.code === operation.start!.code)?.settled;
  // What an operand reads past a list's size, on the state before the event.
  for (const given of [...operation.apply, ...operation.start?.args ?? []].flatMap(item => [item as Operand, ...(item as Action).args ?? []]).flatMap(operandsIn)) {
    if (given.container && given.position !== undefined && kindOf(game, given.container) !== "array") {
      tests.push(`n.read(${given.container - 1}, 0, 0) < ${given.position < 0 ? 1 : given.position + 1}`);
    }
  }
  for (const item of operation.apply) {
    const container = game.containers?.[item.code - 1];
    if (!container) continue;
    if (item.kind === "append") {
      if (container.kind === "stack") tests.push(`${size(item.code)} >= ${container.capacity}`);
      sizes.set(item.code, container.kind === "stack" ? `${size(item.code)} + 1` : `Math.min(${size(item.code)} + 1, ${container.capacity})`);
    } else if (item.kind === "pop") {
      tests.push(`${size(item.code)} < 1`);
      sizes.set(item.code, `${size(item.code)} - 1`);
    } else if (item.kind === "clear") sizes.set(item.code, "0");
    else if (item.kind === "put" && container.kind !== "array") tests.push(`${size(item.code)} <= ${item.index}`);
  }
  if (settled) tests.push(...requestMisfit(game, operation, settled, read) ?? []);
  return tests.length ? [...new Set(tests)].join(" || ") : undefined;
}

const kindOf = (game: GameModel, code: number): Container["kind"] | undefined => game.containers?.[code - 1]?.kind;

/** The tests that a request's amounts pass a field's limit, on the state as the event leaves it; undefined when unknown. */
function requestMisfit(game: GameModel, operation: Operation, settled: { apply: Action[]; arms?: unknown[] }, read: Reading): string[] | undefined {
  const part = game.transactions!.find(item => item.role === "initiator" && item.code === operation.start!.code)!;
  if (settled.arms || [...operation.apply, ...settled.apply].some(item => item.kind === "callback")) return undefined;
  const after = new Map<number, string>();
  const value = (code: number) => after.get(code) ?? `n.read(${code - 1})`;
  // The event's own writes stop at their fields' limits.
  for (const item of operation.apply) {
    const field = game.fields[item.code - 1];
    if (!["set", "add", "subtract", "addClamped", "subtractClamped"].includes(item.kind) || !field) continue;
    after.set(item.code, isDeviceOrFlag(field) ? read(item) : `Math.max(${field.min ?? 0}, Math.min(${field.max ?? 0xffff_ffff}, ${stepped(item, value(item.code), read(item))}))`);
  }
  // The request's words: the data and the offer as the event gives them, the answer at its least until it comes.
  const words = new Map<number, string>();
  [...part.data, ...part.offer].forEach((word, index) => {
    const given = operation.start!.args[index];
    if (given && !given.holds) words.set(word.code, given.valueField ? value(given.valueField) : read(given));
  });
  for (const word of part.answer) words.set(word.code, String(word.min));
  const amount = (item: Operand): string | undefined => {
    if (item.arith || item.container || item.self || item.counterpart) return undefined;
    if (item.valueField) return value(item.valueField);
    return item.capture ? words.get(item.capture) : String(item.value);
  };
  const before = new Map(after);
  const changed = new Map<number, string>();
  const tests: string[] = [];
  for (const item of settled.apply) {
    const field = game.fields[item.code - 1];
    const given = amount(item);
    if (!field || given === undefined || !["set", "add", "subtract", "addClamped", "subtractClamped"].includes(item.kind)) return undefined;
    const old = changed.get(item.code) ?? before.get(item.code) ?? `n.read(${item.code - 1})`;
    const next = stepped(item, old, given);
    const min = field.min ?? 0, max = field.max ?? 0xffff_ffff;
    if (item.kind === "subtract") tests.push(`${next} < 0`);
    changed.set(item.code, item.kind.endsWith("Clamped") ? `Math.max(${min}, Math.min(${max}, ${next}))` : next);
  }
  for (const [code, left] of changed) {
    const field = game.fields[code - 1];
    if (left.startsWith("Math.max(")) continue;
    tests.push(`${left} < ${field.min ?? 0}`, `${left} > ${field.max ?? 0xffff_ffff}`);
  }
  return tests;
}

/** The value a write leaves, before any limit. */
function stepped(item: Action, old: string, amount: string): string {
  return item.kind === "set" ? amount : `(${old} ${item.kind.startsWith("add") ? "+" : "-"} ${amount})`;
}

/** The guard of an event that spends a refused timer, beside its own tests. */
export function spentGuard(game: GameModel, operation: Operation, read: Reading, guardOf: (predicate: Predicate) => string): string[] {
  if (operation.spends!.of) return [`(${misfit(game, game.operations[operation.spends!.of - 1], read)})`];
  const arms = game.operations.filter(item => item.due === operation.due && !item.spends);
  return undecided(game, arms.map(item => operationPredicates(game, item)), guardOf);
}
