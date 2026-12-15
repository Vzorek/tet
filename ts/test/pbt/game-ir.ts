// The games that the property-based tests of the compiler generate (docs/development.md#property-based-tests-of-the-compiler),
// as plain data: JSON, so that a failing case is saved and replayed as it is. `emitProject` writes one as the
// TypeScript project an author would write, so that a build runs the whole pipeline, types included.

export type Scope = "local" | "neighborhood" | "global";
export type WriteOp = "set" | "add" | "subtract" | "addClamped" | "subtractClamped";
export type Test = "atLeast" | "atMost" | "is" | "isNot";
export type ArithOp = "plus" | "minus" | "times" | "div" | "mod" | "least" | "most" | "clamp";

/** A number field, a Flag (0 or 1) or a Sum (0 up) of a class's state; `setup` starts it from a setup value of its name. */
export type Field = (
  | { kind: "number"; name: string; scope: Scope; min: number; max: number; init: number; setup?: boolean }
  | { kind: "flag"; name: string; scope: Scope }
  | { kind: "sum"; name: string; scope: Scope; init: number }
  | { kind: "oneOf"; name: string; scope: Scope; names: string[]; init: number }) & {
  /** The codec written instead of the field's own (mutations). */
  raw?: string;
};

/** A param: a setup value (each device's `value` given by the scenario or setup), a runtime one, or a literal. */
export interface Param {
  name: string;
  kind: "setup" | "runtime" | "literal";
  min: number;
  max: number;
  /** The literal's number; a runtime param's start; the value a setup or scenario gives a setup param. */
  value: number;
}

/** An input event, `cls.input(name, { v: event.u32(min, max) })`, and the values its device adapter's buttons send. */
export interface Input {
  name: string;
  values: { name: string; min: number; max: number }[];
  /** Each button's values, one per input value, in order; a value out of range is refused on the device. */
  presses: number[][];
}

export type Operand =
  | { k: "lit"; v: number }
  | { k: "field"; field: string }
  | { k: "param"; param: string }
  | { k: "gameParam"; param: string }
  | { k: "input"; input: string; value: string }
  | { k: "bound"; field: string; which: "min" | "max" }
  | { k: "op"; op: ArithOp; args: Operand[] }
  | { k: "timeline"; event: string; value: string }
  | { k: "raw"; text: string; mark?: string };

export type Pred =
  | { k: "cmp"; field: string; test: Test; rhs: Operand }
  | { k: "paramCmp"; param: string; test: Test; rhs: Operand }
  | { k: "all"; items: Pred[] }
  | { k: "elapsed"; ms: number }
  | { k: "near"; cls: string }
  | { k: "keyed"; keyed: string; entry: string; test: "atLeast" | "atMost"; v: number }
  | { k: "key"; field: string; test: "is" | "isNot"; value: number }
  | { k: "raw"; text: string; mark?: string };

export type Act =
  | { k: "write"; op: WriteOp; field: string; amount: Operand }
  | { k: "raise"; field: string }
  | { k: "sumAdd"; field: string; amount: Operand }
  | { k: "gameAdd"; field: string; amount: number }
  | { k: "start"; timer: string; ms: number }
  | { k: "cancel"; timer: string }
  | { k: "send"; event: string; data: Record<string, Operand> }
  | { k: "request"; request: string; data: Record<string, Operand> }
  | { k: "keyedAdd"; keyed: string; entry: string; amount: number }
  | { k: "setKey"; field: string; value: number }
  | { k: "bounded"; field: string; op: "add" | "subtract"; amount: number }
  | { k: "branch"; body: Body }
  | { k: "raw"; text: string; mark?: string };

export type Body =
  | { k: "acts"; acts: Act[] }
  | { k: "guards"; arms: { when: Pred; acts: Act[] }[]; otherwise?: Act[] }
  | { k: "match"; field: string; arms: { value: number; acts: Act[] }[]; otherwise?: Act[] };

export type Trigger =
  | { k: "button"; name: string }
  | { k: "input"; input: string }
  | { k: "timer"; timer: string }
  | { k: "every"; ms: number }
  | { k: "timeline"; event: string }
  | { k: "request"; request: string }
  | { k: "transaction"; name: string; other: string };

export interface Rule {
  trigger: Trigger;
  pre?: Pred;
  body: Body;
  /** For a transaction's rule: what the transaction is (the initiator's class owns the rule). */
  transaction?: Transaction;
  /** Text emitted instead of the whole rule (mutations). */
  raw?: { text: string; mark?: string };
}

/** A trade with the nearest device of `other`: the request's half writes this class, the response's the other. */
export interface Transaction {
  onPart: "assumeFailed" | "assumeSucceeded";
  offer: Record<string, { field: string } | { min: number; max: number; value: Operand }>;
  answer: Record<string, { field: string } | { min: number; max: number; value: Operand }>;
  requestTest?: Pred;
  request: Act[];
  responseTest?: Pred;
  response: Act[];
}

export interface Class {
  name: string;
  params: Param[];
  fields: Field[];
  inputs: Input[];
  timers: string[];
  rules: Rule[];
  /** Field names its adapter's render reads, so that they are read. */
  shows: string[];
  /** The name in `deviceClass({ name })`, if not `name` (mutations). */
  label?: string;
  /** The setup's link line instead of the generated one (mutations). */
  link?: string;
  /** How the setup links its devices: by name (the default), by colour, or by hand. */
  linkBy?: "name" | "colour" | "manually";
}

export interface TimelineEvent { name: string; data: { name: string; min: number; max: number }[]; once?: boolean }
export interface Request { name: string; data: { name: string; min: number; max: number }[] }

export type Invariant =
  | { k: "total"; fields: { cls: string; field: string }[]; test: "atMost" | "atLeast"; value: number }
  | { k: "conserved"; fields: { cls: string; field: string }[] }
  | { k: "classCheck"; cls: string; field: string; below: number }
  | { k: "raw"; text: string; mark?: string };

export interface GameClass {
  params: Param[];
  /** Root-only numbers. */
  fields: Field[];
  /** Values of the game: Sums. */
  sums: { name: string; init: number }[];
  /** Values of the game kept by entry, `keyed({ points: Sum() }, names)`. */
  keyed?: { name: string; names: string[] }[];
  /** Values of the game that a change may lower, with a full root: `Bounded(range, init)`. */
  bounded?: { name: string; min: number; max: number; init: number }[];
  inputs: Input[];
  timers: string[];
  rules: Rule[];
}

export interface Game {
  root: "partial" | "full";
  game?: GameClass;
  classes: Class[];
  timeline: TimelineEvent[];
  requests: Request[];
  invariants: Invariant[];
  /** Write a setup file that links a device of each class by name with its setup values. */
  setup: boolean;
  /** Extra statements at the end of game.ts, before definePackage (mutations). */
  extra: { text: string; mark?: string }[];
  /** Extra setup statements (mutations), before `export default setup`. */
  setupExtra: { text: string; mark?: string }[];
  /** Text after the definePackage options (mutations), as `, neighborhood: { … }`. */
  packageExtra?: { text: string; mark?: string };
  /** Classes declared by `extra` statements, listed in definePackage too (mutations). */
  extraClasses?: string[];
  /** Marks the emitter gives (`field:f3`), also known by these names (mutations). */
  renames?: Record<string, string>;
}

/** Where a part of the source is: file and offsets. */
export interface Span { file: string; start: number; end: number }

export interface Project {
  files: Record<string, string>;
  /** Marked parts of the source, by mark: `rule:<cls>:<i>`, `pre:<cls>:<i>`, `arm:<cls>:<i>:<j>` and mutation marks. */
  spans: Record<string, Span>;
}

/** The class's name in code; `game` for the root's. */
export const gameName = "game";

class Writer {
  text = "";
  spans: Record<string, Span> = {};
  constructor(readonly file: string) {}
  write(text: string): this { this.text += text; return this; }
  mark(mark: string | undefined, fn: () => void): void {
    const start = this.text.length;
    fn();
    if (mark !== undefined) this.spans[mark] = { file: this.file, start, end: this.text.length };
  }
}

/** Finds the class that owns a name, for references between classes (transactions' responses). */
function owner(game: Game, field: string): string {
  for (const cls of game.classes) if (cls.fields.some(item => item.name === field)) return cls.name;
  if (game.game?.fields.some(item => item.name === field)) return gameName;
  if (game.game?.sums.some(item => item.name === field)) return gameName;
  if (game.game?.bounded?.some(item => item.name === field)) return gameName;
  throw new Error(`No class has field ${field}`);
}

function fieldRef(game: Game, field: string): string {
  const cls = owner(game, field);
  if (cls === gameName) {
    return game.game!.sums.some(item => item.name === field) || game.game!.bounded?.some(item => item.name === field)
      ? `game.state.global.${field}` : `game.state.local.${field}`;
  }
  const declared = game.classes.find(item => item.name === cls)!.fields.find(item => item.name === field)!;
  return `${cls}.state.${declared.scope}.${field}`;
}

function paramOwner(game: Game, param: string): string {
  for (const cls of game.classes) if (cls.params.some(item => item.name === param)) return cls.name;
  if (game.game?.params.some(item => item.name === param)) return gameName;
  throw new Error(`No class has param ${param}`);
}

/** The name at `index` of a oneOf field's names, as rules write it. */
function keyName(game: Game, field: string, index: number): string {
  for (const cls of game.classes) {
    const declared = cls.fields.find(item => item.name === field);
    if (declared?.kind === "oneOf") return JSON.stringify(declared.names[index]);
  }
  return String(index);
}

export function emitProject(game: Game): Project {
  const w = new Writer("/game.ts");
  const operand = (o: Operand): string => {
    switch (o.k) {
      case "lit": return String(o.v);
      case "field": return fieldRef(game, o.field);
      case "param": return `${paramOwner(game, o.param)}.params.${o.param}`;
      case "gameParam": return `game.params.${o.param}`;
      case "input": return `${o.input}.${o.value}`;
      case "bound": return `${fieldRef(game, o.field)}.${o.which}`;
      case "op": return `${o.op}(${o.args.map(operand).join(", ")})`;
      case "timeline": return `${o.event}.data.${o.value}`;
      case "raw": return o.text;
    }
  };
  // Operands and the like are emitted inline through `w`, so that a raw part's mark finds its offsets.
  const emitOperand = (o: Operand) => {
    if (o.k === "raw") w.mark(o.mark, () => w.write(o.text));
    else if (o.k === "op") {
      w.write(`${o.op}(`);
      o.args.forEach((arg, i) => { if (i) w.write(", "); emitOperand(arg); });
      w.write(")");
    } else w.write(operand(o));
  };
  const emitPred = (p: Pred) => {
    switch (p.k) {
      case "cmp": w.write(`${fieldRef(game, p.field)}.${p.test}(`); emitOperand(p.rhs); w.write(")"); return;
      case "paramCmp": w.write(`${paramOwner(game, p.param)}.params.${p.param}.${p.test}(`); emitOperand(p.rhs); w.write(")"); return;
      case "all": w.write("all("); p.items.forEach((item, i) => { if (i) w.write(", "); emitPred(item); }); w.write(")"); return;
      case "elapsed": w.write(`elapsed(${p.ms})`); return;
      case "near": w.write(`${p.cls}.near`); return;
      case "keyed": w.write(`game.state.global.${p.keyed}.get(${JSON.stringify(p.entry)}).points.${p.test}(${p.v})`); return;
      case "key": w.write(`${fieldRef(game, p.field)}.${p.test}(${keyName(game, p.field, p.value)})`); return;
      case "raw": w.mark(p.mark, () => w.write(p.text)); return;
    }
  };
  const emitData = (data: Record<string, Operand>) => {
    w.write("{ ");
    Object.entries(data).forEach(([name, value], i) => { if (i) w.write(", "); w.write(`${name}: `); emitOperand(value); });
    w.write(" }");
  };
  const emitAct = (a: Act, mark: string) => {
    switch (a.k) {
      case "write": w.write(`${fieldRef(game, a.field)}.${a.op}(`); emitOperand(a.amount); w.write(")"); return;
      case "raise": w.write(`${fieldRef(game, a.field)}.raise()`); return;
      case "sumAdd": w.write(`${fieldRef(game, a.field)}.add(`); emitOperand(a.amount); w.write(")"); return;
      case "gameAdd": w.write(`game.state.global.${a.field}.add(${a.amount})`); return;
      case "start": w.write(`${a.timer}.start(${a.ms})`); return;
      case "cancel": w.write(`${a.timer}.cancel()`); return;
      case "send": w.write(`${a.event}.send(`); emitData(a.data); w.write(")"); return;
      case "request": w.write(`${a.request}.send(`); emitData(a.data); w.write(")"); return;
      case "setKey": w.write(`${fieldRef(game, a.field)}.set(${keyName(game, a.field, a.value)})`); return;
      case "keyedAdd": w.write(`game.state.global.${a.keyed}.get(${JSON.stringify(a.entry)}).points.add(${a.amount})`); return;
      case "bounded": w.write(`game.state.global.${a.field}.${a.op}(${a.amount})`); return;
      case "branch": emitBody(a.body, mark); return;
      case "raw": w.mark(a.mark, () => w.write(a.text)); return;
    }
  };
  const emitActs = (acts: Act[], mark: string) => {
    if (acts.length === 1) { emitAct(acts[0], `${mark}:0`); return; }
    w.write("[");
    acts.forEach((a, i) => { if (i) w.write(", "); emitAct(a, `${mark}:${i}`); });
    w.write("]");
  };
  const emitBody = (b: Body, mark: string) => {
    if (b.k === "acts") { emitActs(b.acts, mark); return; }
    w.write(b.k === "guards" ? "guards()" : `match(${fieldRef(game, b.field)})`);
    b.arms.forEach((arm, j) => {
      w.write("\n    .when(");
      w.mark(`${mark}/arm${j}`, () => {
        if (b.k === "guards") emitPred((arm as { when: Pred }).when);
        else w.write(keyName(game, b.field, (arm as { value: number }).value));
      });
      w.write(", ");
      emitActs(arm.acts, `${mark}/arm${j}`);
      w.write(")");
    });
    if (b.otherwise) {
      w.write("\n    ");
      w.mark(`${mark}/else`, () => { w.write(".else("); emitActs(b.otherwise!, `${mark}/else`); w.write(")"); });
    }
  };
  const emitMessage = (map: Transaction["offer"]) => {
    w.write("{ ");
    Object.entries(map).forEach(([name, entry], i) => {
      if (i) w.write(", ");
      w.write(`${name}: `);
      if ("field" in entry) w.write(fieldRef(game, entry.field));
      else { w.write(`event.u32(${entry.min}, ${entry.max}, `); emitOperand(entry.value); w.write(")"); }
    });
    w.write(" }");
  };
  const emitRule = (cls: string, rule: Rule, index: number) => {
    const mark = `rule:${cls}:${index}`;
    if (rule.raw) { w.mark(rule.raw.mark ?? mark, () => w.write(rule.raw!.text)); w.write("\n"); return; }
    w.mark(mark, () => {
      const t = rule.trigger;
      if (t.k === "transaction") {
        const x = rule.transaction!;
        w.write(`const ${t.name} = transaction({ onPart: "${x.onPart}", offer: `);
        emitMessage(x.offer);
        w.write(", answer: ");
        emitMessage(x.answer);
        w.write(" });\n");
        w.write(`${cls}.on("${t.name}", ${t.name}\n    .request(`);
        if (x.requestTest) { w.mark(`${mark}/requestTest`, () => emitPred(x.requestTest!)); w.write(", "); }
        emitActs(x.request, `${mark}/request`);
        w.write(")\n    .response(");
        if (x.responseTest) { w.mark(`${mark}/responseTest`, () => emitPred(x.responseTest!)); w.write(", "); }
        emitActs(x.response, `${mark}/response`);
        w.write("))");
      } else if (t.k === "every") {
        w.write(`${cls}.every(${t.ms}, `);
        emitBody(rule.body, mark);
        w.write(")");
      } else {
        const event = t.k === "button" ? JSON.stringify(t.name) : t.k === "input" ? t.input : t.k === "timer" ? t.timer
          : t.k === "timeline" ? t.event : t.request;
        w.write(`${cls}.on(${event}, `);
        emitBody(rule.body, mark);
        w.write(")");
      }
      if (rule.pre) { w.write(".precondition("); w.mark(`pre:${cls}:${index}`, () => emitPred(rule.pre!)); w.write(")"); }
      w.write(";");
    });
    w.write("\n");
  };
  const paramText = (p: Param) => p.kind === "literal" ? `literal.number(${p.value})`
    : p.kind === "runtime" ? `runtime.number({ min: ${p.min}, max: ${p.max} }, ${p.value})`
    : `setup.number({ min: ${p.min}, max: ${p.max} })`;
  const fieldText = (f: Field) => f.kind === "flag" ? "Flag()" : f.kind === "sum" ? `Sum(${f.init})`
    : f.kind === "oneOf" ? `oneOf(${JSON.stringify(f.names)} as const, ${JSON.stringify(f.names[f.init])})`
    : `number({ min: ${f.min}, max: ${f.max} }, ${f.setup ? `setup.number({ min: ${f.min}, max: ${f.max} })` : f.init})`;
  // Each field marked `field:<name>`, its declaration as written (or a mutation's text).
  const emitGroups = (fields: Field[]) => {
    const scopes = (["local", "neighborhood", "global"] as const).filter(scope => fields.some(f => f.scope === scope));
    scopes.forEach((scope, i) => {
      w.write(`${i ? ", " : ""}${scope}: { `);
      fields.filter(f => f.scope === scope).forEach((f, j) => {
        if (j) w.write(", ");
        w.mark(`field:${f.name}`, () => w.write(`${f.name}: ${f.raw ?? fieldText(f)}`));
      });
      w.write(" }");
    });
  };

  w.write(`import { definePackage, deviceClass, defineGame, number, Flag, Sum, event, setup, runtime, literal, guards, match, all, ` +
    `elapsed, plus, minus, times, div, mod, least, most, clamp, transaction, invariant, total, conserved, keyed, Bounded, oneOf } from "./authoring.js";\n\n`);
  if (game.game) {
    const g = game.game;
    const params = g.params.length ? `params: { ${g.params.map(p => `${p.name}: ${paramText(p)}`).join(", ")} }, ` : "";
    const local = g.fields.length ? `local: { ${g.fields.map(f => `${f.name}: ${fieldText(f)}`).join(", ")} }` : "";
    const values = [...g.sums.map(s => `${s.name}: Sum(${s.init})`),
      ...(g.keyed ?? []).map(k => `${k.name}: keyed({ points: Sum() }, ${JSON.stringify(k.names)} as const)`),
      ...(g.bounded ?? []).map(b => `${b.name}: Bounded({ min: ${b.min}, max: ${b.max} }, ${b.init})`)];
    const global = values.length ? `global: { ${values.join(", ")} }` : "";
    w.write(`export const game = defineGame({ ${params}state: { ${[local, global].filter(Boolean).join(", ")} } });\n`);
  }
  for (const cls of game.classes) {
    const params = cls.params.length ? `params: { ${cls.params.map(p => `${p.name}: ${paramText(p)}`).join(", ")} }, ` : "";
    w.mark(`class:${cls.name}`, () => {
      w.write(`export const ${cls.name} = deviceClass({ name: ${JSON.stringify(cls.label ?? cls.name)}, ${params}state: { `);
      emitGroups(cls.fields);
      w.write(" } });");
    });
    w.write("\n");
  }
  for (const event of game.timeline) {
    w.write(`export const ${event.name} = game.timelineEvent("${event.name}", { ${event.data.map(d => `${d.name}: event.u32(${d.min}, ${d.max})`).join(", ")} }` +
      `${event.once ? ", { once: true }" : ""});\n`);
  }
  for (const request of game.requests) {
    w.write(`export const ${request.name} = game.request("${request.name}", { ${request.data.map(d => `${d.name}: event.u32(${d.min}, ${d.max})`).join(", ")} });\n`);
  }
  const rulesOf = (cls: string, inputs: Input[], timers: string[], rules: Rule[]) => {
    for (const input of inputs) {
      w.write(`const ${input.name} = ${cls}.input("${input.name}", { ${input.values.map(v => `${v.name}: event.u32(${v.min}, ${v.max})`).join(", ")} });\n`);
    }
    for (const timer of timers) w.write(`const ${timer} = ${cls}.timer("${timer}");\n`);
    rules.forEach((rule, i) => emitRule(cls, rule, i));
  };
  w.write("\n");
  if (game.game) rulesOf(gameName, game.game.inputs, game.game.timers, game.game.rules);
  for (const cls of game.classes) rulesOf(cls.name, cls.inputs, cls.timers, cls.rules);
  for (const extra of game.extra) { w.mark(extra.mark, () => w.write(extra.text)); w.write("\n"); }

  const invariants = game.invariants.map((inv, i) => {
    const ref = (f: { cls: string; field: string }) => fieldRef(game, f.field);
    if (inv.k === "total") return `invariant("i${i}", total(${inv.fields.map(ref).join(", ")}).${inv.test}(${inv.value}))`;
    if (inv.k === "conserved") return `invariant("i${i}", conserved(${inv.fields.map(ref).join(", ")}))`;
    if (inv.k === "raw") return inv.text;
    return undefined;
  });
  for (const inv of game.invariants) {
    if (inv.k === "classCheck") w.write(`${inv.cls}.invariant("below${inv.field}", state => state.${inv.field} <= ${inv.below});\n`);
  }
  const adapters = [...(game.game?.inputs.length || game.game?.rules.some(r => r.trigger.k === "button") ? [gameName] : []),
    ...game.classes.map(cls => cls.name)];
  w.write(`\nexport default definePackage({ root: "${game.root}", classes: [${[...game.classes.map(cls => cls.name), ...game.extraClasses ?? []].join(", ")}], ` +
    `adapters: { ${adapters.map(name => `${name}: { generic: "./${name}-generic.ts" }`).join(", ")} }`);
  const listed = invariants.filter(text => text !== undefined);
  if (listed.length) {
    w.write(", invariants: [");
    game.invariants.forEach((inv, i) => {
      if (inv.k === "classCheck") return;
      if (w.text.endsWith("[") === false) w.write(", ");
      w.mark(inv.k === "raw" ? inv.mark : undefined, () => w.write(invariants[i]!));
    });
    w.write("]");
  }
  if (game.packageExtra) w.mark(game.packageExtra.mark, () => w.write(game.packageExtra!.text));
  w.write(" });\n");

  const files: Record<string, string> = { "/game.ts": w.text };
  const spans = { ...w.spans };
  for (const name of adapters) files[`/${name}-generic.ts`] = emitAdapter(game, name);
  if (game.setup || game.setupExtra.length) {
    const s = new Writer("/setup.ts");
    s.write(`import { createSetup } from "./authoring.js";\nimport * as rules from "./game.js";\n\n`);
    s.write(`const setup = createSetup(rules, { number: 1, name: "generated" });\n`);
    const gameParams = [...game.game?.params.filter(p => p.kind === "setup").map(p => [p.name, p.value]) ?? [],
      ...game.game?.fields.flatMap(f => f.kind === "number" && f.setup ? [[f.name, f.init]] : []) ?? []];
    if (gameParams.length) s.write(`setup.setParams({ ${gameParams.map(([name, value]) => `${name}: ${value}`).join(", ")} });\n`);
    game.classes.forEach((cls, i) => {
      s.write(`const linked${i} = setup.materialize(rules.${cls.name});\n`);
      const values = `{ ${setupValues(cls).map(([name, value]) => `${name}: ${value}`).join(", ")} }`;
      s.mark(`setup:${cls.name}`, () => s.write(cls.link ?? (cls.linkBy === "colour" ? `linked${i}.linkByColour(${i + 1}, ${values});`
        : cls.linkBy === "manually" ? `linked${i}.linkManually({ min: 1, max: ${i + 2} }, ${values});` : `linked${i}.linkByName("D${i}", ${values});`)));
      s.write("\n");
    });
    for (const extra of game.setupExtra) { s.mark(extra.mark, () => s.write(extra.text)); s.write("\n"); }
    s.write("\nexport default setup;\n");
    files["/setup.ts"] = s.text;
    Object.assign(spans, s.spans);
  }
  for (const [from, to] of Object.entries(game.renames ?? {})) if (spans[from]) spans[to] = spans[from];
  return { files, spans };
}

/** A class's setup values and the values its devices get: its setup params, and its fields that start from setup. */
export function setupValues(cls: Class): [string, number][] {
  return [
    ...cls.params.filter(p => p.kind === "setup").map(p => [p.name, p.value] as [string, number]),
    ...cls.fields.filter(f => f.kind === "number" && f.setup).map(f => [f.name, (f as { init: number }).init] as [string, number]),
  ];
}

/** The button of an input's press: its name and values, `in0_3_7`. */
export function pressButton(input: Input, values: number[]): string {
  return [input.name, ...values].join("_");
}

/** A generic device adapter: a button for each rule's event and each press of an input; a render that reads `shows`. */
function emitAdapter(game: Game, name: string): string {
  const rules = name === gameName ? game.game!.rules : game.classes.find(cls => cls.name === name)!.rules;
  const inputs = name === gameName ? game.game!.inputs : game.classes.find(cls => cls.name === name)!.inputs;
  const shows = name === gameName ? [] : game.classes.find(cls => cls.name === name)!.shows;
  const fields = name === gameName ? [] : game.classes.find(cls => cls.name === name)!.fields;
  const buttons = rules.flatMap(rule => rule.trigger.k === "button" ? [`    ${rule.trigger.name}: () => game.events.${rule.trigger.name}(),`] : []);
  for (const input of inputs) {
    for (const press of input.presses) {
      buttons.push(`    ${pressButton(input, press)}: () => game.events.${input.name}(${press.join(", ")}),`);
    }
  }
  const reads = shows.map(field => {
    const declared = fields.find(f => f.name === field)!;
    const read = `game.state.${declared.scope}.${field}.get()`;
    return declared.kind === "flag" ? `(${read} ? 1 : 0)` : read;
  });
  return `import { defineAdapter } from "./authoring.js";\nimport type { ${name} } from "./game.js";\n\n` +
    `defineAdapter<typeof ${name}>(game => ({\n  on: {\n${buttons.join("\n")}\n  },\n` +
    `  render(_event, api) { api.text(${reads.length ? reads.map(read => `String(${read})`).join(' + " " + ') : '"-"'}); },\n}));\n`;
}
