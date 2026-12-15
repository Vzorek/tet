import ts from "typescript";
import { adapterTables } from "./adapter-core.js";
import { callOf } from "./authoring.js";
import type { Definition } from "./definition.js";
import { containerBytes, fieldWidth } from "./layout.js";
import type { RuntimePackage } from "./runtime-package.js";
import {
  ruleArms, type Action, type Capture, type GameModel, type Operand, type Predicate, type RuleArm,
} from "./game-model.js";

/** Warning: a rule, a timeline event, a request, an event or a class that the game can never use (docs/errors.md). */
export const neverHappensCode = 1030;
/** Information: a field nothing reads or nothing changes (docs/errors.md). */
export const unusedFieldCode = 1031;
/** Information: a response that takes one trade at a time (docs/errors.md). */
export const oneTradeCode = 1032;

export interface Finding { node?: ts.Node; code: number; category: ts.DiagnosticCategory; message: string }

const warning = ts.DiagnosticCategory.Warning;
const information = ts.DiagnosticCategory.Message;
/** Actions that write a scalar field `code`, and of them those that write it other than by an amount. */
const scalarWrites = new Set<Action["kind"]>(["add", "subtract", "subtractClamped", "addClamped", "set", "schedule"]);
const amounts = new Set<Action["kind"]>(["add", "subtract", "subtractClamped", "addClamped"]);
const containerWrites = new Set<Action["kind"]>(["append", "pop", "clear", "put"]);
/** Predicates of scalar field `code`, and of container `code`. */
const fieldTests = new Set<Predicate["source"]>(["field", "atMost", "due", "equal", "differs"]);

/** What each class's rules read and write: field and container indexes, from 0. */
interface Uses { read: Set<number>; written: Set<number>; containersRead: Set<number>; containersWritten: Set<number> }

/** A device adapter as built: its class, device type and code. */
export interface BuiltAdapter { className: string; deviceType: string; code: string }

/** The identifiers an adapter's own code writes out: without the console's state line, which names every field. */
function adapterWords(code: string): Set<string> {
  return new Set(code.replace(/^\/\/tet-state .*$/m, "").match(/[A-Za-z_$][\w$]*/g));
}

/**
 * What can never happen in `games` (docs/errors.md#game1030): a timer rule of a guest class, which never fires on a card;
 * a timeline event sent with no reaction, or reacted to and never sent; a request no class sends; an event of a class
 * with device adapters that none of them fires. Then fields nothing reads or changes (GAME1031), and responses that
 * take one trade at a time (GAME1032). `adapters` are the built device adapters; `invariants` the package's bundle.
 */
export function reachabilityFindings(games: readonly GameModel[], adapters: readonly BuiltAdapter[],
  invariants?: string): Finding[] {
  const findings: Finding[] = [];
  const nameOf = (game: GameModel) => game.classInfo?.name ?? "game";

  // Timer rules of a guest: a card keeps when its timer ends, and no visit runs the rule (docs/cards.md).
  for (const game of games.filter(item => item.guest)) {
    const seen = new Set<number>();
    for (const operation of game.operations) {
      if (operation.due === undefined || seen.has(operation.due)) continue;
      seen.add(operation.due);
      const timer = game.fields[operation.due - 1]?.name.replace(/__due$/, "") ?? operation.name;
      if (!game.operations.some(item => item.due === operation.due && (item.apply.length || item.start))) continue;
      findings.push({ node: operation.sourceNode, code: neverHappensCode, category: warning, message: `The rule of timer ` +
        `"${timer}" never runs: "${nameOf(game)}" is a guest class, and on a card a timer never fires; a visit runs no ` +
        `rule that is due (docs/cards.md). Its adapter can still show when it ends, with game.scheduled("${timer}").` });
    }
  }

  // What every rule of every class does and tests, as arms.
  const rulesOf = (game: GameModel): RuleArm[] => [
    ...game.operations.flatMap(operation => [
      { predicates: [...operation.predicates ?? (operation.predicate ? [operation.predicate] : []), ...operation.post ?? []],
        apply: [...operation.apply, ...operation.reconcile, ...operation.merge?.apply ?? []] },
    ]),
    ...(game.reactions ?? []).flatMap(ruleArms),
    ...(game.requests ?? []).flatMap(ruleArms),
    ...(game.transactions ?? []).flatMap(part => [
      ...part.respond ? ruleArms(part.respond) : [],
      ...part.settled ? ruleArms(part.settled) : [],
      ...part.check ? [{ predicates: part.check.predicates, apply: [] }] : [],
    ]),
  ];

  // Timeline events: sent by a rule, a callback's api or a schedule step, and reacted to.
  const sent = new Set<number>();
  const reacted = new Set<number>();
  const requested = new Set<number>();
  for (const game of games) {
    for (const arm of rulesOf(game)) {
      for (const action of arm.apply) {
        if (action.kind === "push") sent.add(action.code);
        if (action.kind === "send") requested.add(action.code);
        if (action.kind === "callback") {
          for (const effect of game.callbacks?.[action.code - 1]?.effects ?? []) {
            if (effect.kind === "push") sent.add(effect.code);
            if (effect.kind === "send") requested.add(effect.code);
          }
        }
      }
    }
    for (const reaction of game.reactions ?? []) reacted.add(reaction.timelineEvent);
  }
  // A lasting timeline event's end comes when it is sent, and reacting to its end is reacting to it.
  for (const event of games[0]?.package?.timelineEvents ?? []) {
    if (event.ends === undefined) continue;
    if (sent.has(event.ends)) sent.add(event.code);
    if (reacted.has(event.code)) reacted.add(event.ends);
  }
  for (const event of games[0]?.package?.timelineEvents ?? []) {
    if (event.param || event.ends !== undefined) continue;
    if (!sent.has(event.code) && reacted.has(event.code)) {
      findings.push({ node: event.sourceNode, code: neverHappensCode, category: warning, message: `Nothing sends timeline ` +
        `event "${event.name}": no rule or schedule step sends it, so the reactions to it never run.` });
    } else if (sent.has(event.code) && !reacted.has(event.code)) {
      findings.push({ node: event.sourceNode, code: neverHappensCode, category: warning, message: `No class reacts to ` +
        `timeline event "${event.name}": sending it changes nothing, and takes room in the timeline. React to it with ` +
        `cls.on(${event.name}, action), or do not send it.` });
    } else if (!sent.has(event.code)) {
      findings.push({ node: event.sourceNode, code: neverHappensCode, category: warning, message: `Timeline event ` +
        `"${event.name}" is neither sent nor reacted to.` });
    }
  }
  for (const game of games) {
    for (const request of game.requests ?? []) {
      if (requested.has(request.code)) continue;
      findings.push({ node: request.sourceNode, code: neverHappensCode, category: warning, message: `No class sends ` +
        `request "${request.name}", so the root's rule for it never runs.` });
    }
  }

  // Events of a class with device adapters that none of them fires: only the runtime makes the others.
  for (const game of games) {
    const own = adapters.filter(adapter => adapter.className === nameOf(game));
    if (!own.length) continue;
    const words = own.map(adapter => ({ type: adapter.deviceType, words: adapterWords(adapter.code) }));
    for (const name of Object.keys(adapterTables(game).events)) {
      const operation = game.operations.find(item => (item.event ?? item.name) === name && !item.encounter && !item.tick);
      if (!operation || operation.due !== undefined || operation.schedule !== undefined || operation.param) continue;
      const firing = words.filter(item => item.words.has(name)).map(item => item.type);
      const missing = words.filter(item => !item.words.has(name)).map(item => item.type);
      if (firing.length && missing.length) {
        findings.push({ node: operation.sourceNode, code: neverHappensCode, category: information, message: `On a device ` +
          `of type ${missing.join(" or ")}, class "${nameOf(game)}" never makes event "${name}": only its adapter for ` +
          `${firing.join(" and ")} fires it.` });
      }
      if (firing.length) continue;
      findings.push({ node: operation.sourceNode, code: neverHappensCode, category: warning, message: `No device adapter of ` +
        `class "${nameOf(game)}" (${own.map(item => item.deviceType).join(", ")}) fires event "${name}": no device ` +
        `makes it, so it never happens. Return game.events.${name}(...) from a button's handler.` });
    }
  }

  findings.push(...fieldFindings(games, adapters, invariants, rulesOf));
  findings.push(...oneTradeFindings(games));
  return findings;
}

/** Fields of each class that nothing reads, and state fields that nothing changes (GAME1031). */
function fieldFindings(games: readonly GameModel[], adapters: readonly BuiltAdapter[], invariants: string | undefined,
  rulesOf: (game: GameModel) => RuleArm[]): Finding[] {
  const uses: Uses[] = games.map(() => ({ read: new Set(), written: new Set(), containersRead: new Set(), containersWritten: new Set() }));
  // A field of another class, by its code: owner class × 65536 + field code.
  const byCode = new Map<number, { cls: number; index: number }>();
  games.forEach((game, cls) => game.fields.forEach((field, index) => {
    if (field.ownerClass !== undefined && field.fieldCode !== undefined) byCode.set(field.ownerClass * 0x1_0000 + field.fieldCode, { cls, index });
  }));
  const foreign = (code: number) => {
    const found = byCode.get(code);
    if (found) uses[found.cls].read.add(found.index);
  };

  games.forEach((game, cls) => {
    const use = uses[cls];
    const scoped = (scopes: readonly string[], write: boolean) => game.fields.forEach((field, index) => {
      if (!scopes.includes(field.section === "params" ? "params" : field.scope ?? "local")) return;
      use.read.add(index);
      if (write) use.written.add(index);
    });
    const callback = (code: number, write: boolean) => {
      const parts = game.callbacks?.[code - 1]?.parts ?? [];
      scoped(parts, write);
      if (parts.includes("local")) (game.containers ?? []).forEach((_, index) => {
        use.containersRead.add(index);
        if (write) use.containersWritten.add(index);
      });
    };
    const operand = (item: Operand | undefined): void => {
      if (!item) return;
      if (item.valueField) use.read.add(item.valueField - 1);
      if (item.container) use.containersRead.add(item.container - 1);
      item.arith?.args.forEach(operand);
      item.holds?.forEach(code => predicate(game.predicates[code - 1]));
    };
    const predicate = (item: Predicate | undefined): void => {
      if (!item) return;
      if (fieldTests.has(item.source)) use.read.add(item.code - 1);
      if (item.source === "container") use.containersRead.add(item.code - 1);
      if (item.source === "callback") callback(item.code, false);
      if (item.valueField) use.read.add(item.valueField - 1);
      item.arith?.args.forEach(operand);
      operand(item.slot);
    };
    const action = (item: Action): void => {
      if (scalarWrites.has(item.kind)) use.written.add(item.code - 1);
      if (containerWrites.has(item.kind)) use.containersWritten.add(item.code - 1);
      if (item.kind === "callback") callback(item.code, true);
      if (item.valueField) use.read.add(item.valueField - 1);
      item.arith?.args.forEach(operand);
      operand(item.slot);
      item.args?.forEach(operand);
    };
    const capture = (item: Capture): void => {
      const observe = item.observe;
      if (!observe) return;
      if (["neighborValue", "neighborhoodMax", "neighborhoodSum"].includes(observe.kind)) foreign(observe.code);
      for (const where of observe.where ?? []) foreign(where.code);
      operand(observe.slot);
    };
    for (const arm of rulesOf(game)) {
      arm.predicates.forEach(code => predicate(game.predicates[code - 1]));
      arm.apply.forEach(action);
    }
    for (const operation of game.operations) {
      operation.captures?.forEach(capture);
      operation.start?.args.forEach(operand);
    }
    for (const part of game.transactions ?? []) {
      part.reply?.forEach(operand);
      for (const entry of [...part.offer, ...part.answer]) {
        if (entry.passOn) use.read.add(entry.passOn - 1);
        capture(entry);
      }
      part.data.forEach(capture);
    }
  });
  for (const { cls, index } of games[0]?.package?.devices?.fields ?? []) uses[cls]?.read.add(index);

  // What the invariants name, before the bundle's own list of every field.
  const checked = new Set(invariants?.slice(0, Math.max(0, invariants.lastIndexOf("return { names:"))).match(/[A-Za-z_$][\w$]*/g));
  const findings: Finding[] = [];
  const params = new Map<ts.Node, { name: string; owner: string; read: boolean }>();
  const scheduled = new Set((games[0]?.package?.schedule ?? []).flatMap(step => step.key === undefined ? [] : [step.key]));
  games.forEach((game, cls) => {
    const name = game.classInfo?.name ?? "game";
    const own = adapters.filter(adapter => adapter.className === name);
    const shown = new Set(own.flatMap(adapter => [...adapterWords(adapter.code)]));
    // A device class with no device adapter yet has no screen to show its state on: what it will show is not known. The
    // root needs none.
    const unknown = !own.length && !game.classInfo?.root;
    const use = uses[cls];
    const card = (bytes: number) => game.guest ? ` It takes ${bytes} B on every card.` : "";
    game.fields.forEach((field, index) => {
      if (!field.node || field.name.endsWith("__due")) return;
      const read = unknown || use.read.has(index) || shown.has(field.name) || checked.has(field.name) ||
        field.initializer?.kind === "bundle" && scheduled.has(field.initializer.key);
      if (field.section === "params") {
        // A param of the game is every class's: read if one class reads it.
        const seen = params.get(field.node);
        params.set(field.node, { name: field.name, owner: seen ? "the game" : `class "${name}"`, read: read || !!seen?.read });
        return;
      }
      // A field a setup or a draw starts is each device's own: one that never changes may still be read, as a
      // neighborhood field a param could not be.
      const written = use.written.has(index) || field.initializer?.kind !== "literal";
      if (read && written) return;
      const message = !read && !written
        ? `Nothing uses field "${field.name}" of class "${name}": no rule, adapter or invariant reads or changes it.`
        : !read ? `Nothing reads field "${field.name}" of class "${name}": no rule, adapter, invariant or other class does, ` +
          `so only the admin's live view shows it.`
        : `Nothing changes field "${field.name}" of class "${name}": it keeps its start value. A param, or a literal, says so.`;
      findings.push({ node: field.node, code: unusedFieldCode, category: information,
        message: message + (read ? "" : card(fieldWidth(field))) });
    });
    (game.containers ?? []).forEach((container, index) => {
      const read = unknown || use.containersRead.has(index) || shown.has(container.name) || checked.has(container.name);
      const written = use.containersWritten.has(index);
      if (read && written) return;
      const message = !read && !written ? `Nothing uses ${container.kind} "${container.name}" of class "${name}".`
        : !read ? `Nothing reads ${container.kind} "${container.name}" of class "${name}", so only the admin's live view shows it.`
        : `Nothing changes ${container.kind} "${container.name}" of class "${name}": it stays as it starts.`;
      findings.push({ node: container.node, code: unusedFieldCode, category: information,
        message: message + (read ? "" : card(containerBytes(container))) });
    });
  });
  for (const [node, { name, owner, read }] of params) {
    if (read) continue;
    findings.push({ node, code: unusedFieldCode, category: information, message: `Nothing reads param "${name}" of ` +
      `${owner}: no rule, adapter or invariant does, so the value a setup gives it changes nothing.` });
  }
  return findings;
}

/**
 * Responses that test a field or list their own held part writes other than by an amount: while one trade's part is
 * held, another's test must hold whether that part settles or not, so it is mostly refused (docs/rules.md#transactions).
 */
function oneTradeFindings(games: readonly GameModel[]): Finding[] {
  const findings: Finding[] = [];
  for (const game of games) {
    for (const part of game.transactions ?? []) {
      if (part.role !== "responder" || !part.writes || !part.respond) continue;
      const arms = ruleArms(part.respond);
      const fields = new Set<number>();
      const containers = new Set<number>();
      for (const item of arms.flatMap(arm => arm.apply)) {
        if (scalarWrites.has(item.kind) && !amounts.has(item.kind)) fields.add(item.code);
        if (containerWrites.has(item.kind)) containers.add(item.code);
      }
      const tested = arms.flatMap(arm => arm.predicates).map(code => game.predicates[code - 1]).find(item => item &&
        (fieldTests.has(item.source) && fields.has(item.code) || item.source === "container" && containers.has(item.code)));
      if (!tested) continue;
      const what = tested.source === "container" ? game.containers?.[tested.code - 1]?.name : game.fields[tested.code - 1]?.name;
      findings.push({ node: part.sourceNode, code: oneTradeCode, category: information, message: `Class ` +
        `"${game.classInfo?.name ?? "game"}" takes trade "${part.name}" one at a time: its response tests "${what}", which ` +
        `it also sets. While one trade's part is held, another's test must hold whether that part settles or not, so it ` +
        `is refused until the first settles (docs/rules.md#transactions).` });
    }
  }
  return findings;
}

/**
 * Classes that no setup links a device or card to (GAME1030), when the game has setups: a guest class that a host
 * provisions is linked by it.
 */
export function unlinkedClasses(definition: Definition, built: RuntimePackage): Finding[] {
  const calls = definition.trace.calls;
  if (!calls.some(call => call.kind === "createSetup")) return [];
  const linked = new Set<string>();
  for (const call of calls) {
    const owner = callOf(call.owner);
    if (!call.kind.startsWith("Materialized.") || owner?.kind !== "Setup.materialize") continue;
    const declared = callOf(owner.args[0]);
    const name = (declared?.args[0] as { name?: unknown } | undefined)?.name;
    if (typeof name === "string") linked.add(name);
  }
  built.classes.forEach(item => {
    if (item.provisions !== undefined) linked.add(built.classes[item.provisions].name);
  });
  const findings: Finding[] = [];
  for (const value of definition.trace.classes) {
    const call = callOf(value);
    const name = (call?.args[0] as { name?: unknown } | undefined)?.name;
    if (call?.kind !== "DeviceClass" || typeof name !== "string" || linked.has(name)) continue;
    const guest = (call.args[0] as { guest?: unknown }).guest === true;
    findings.push({ node: definition.node(call), code: neverHappensCode, category: warning, message: guest
      ? `No setup links a card to guest class "${name}", and no host provisions it: no card plays it. Link cards in a ` +
        `setup, with setup.materialize(${name}), or let a host class provision it.`
      : `No setup links a device to class "${name}": a device plays it only when the organizer gives it the class by ` +
        `hand. Link devices in a setup, with setup.materialize(${name}).` });
  }
  return findings;
}
