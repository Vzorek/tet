import fc from "fast-check";
import type { BrowserDiagnostic } from "../../analysis/browser-game.js";
import { actionsArbitrary, play, type Action } from "./differential.js";
import { emitProject, type Body, type Class, type Field, type Game, type Operand, type Pred, type Project, type Rule, type Span } from "./game-ir.js";
import { gameArbitrary } from "./generators.js";
import { buildProject, describe, errors, loadEngineModule, type Built } from "./harness.js";
import { mutationArbitrary, type Mutated, type Stage } from "./mutations.js";
import { evalPred, newDevice, type Device } from "./reference.js";

// The properties of the compiler that the property-based tests check (docs/development.md#property-based-tests-of-the-compiler).
// Each has an arbitrary and a check; a check throws, with what it found, when the property does not hold. A saved
// failing case (test/fixtures/pbt/) is the value its check failed on, replayed by `check` as it is.

export interface Property<T> {
  name: string;
  /** What it says, for the runner's output. */
  says: string;
  arbitrary: () => fc.Arbitrary<T>;
  check: (value: T) => Promise<void>;
  /** Needs the devices' engine (simulator/), to play the game. */
  engine?: boolean;
}

export class Failure extends Error {}

function fail(message: string, project?: Project, built?: Built): never {
  const lines = [message];
  if (built) lines.push("diagnostics:", ...built.diagnostics.map(item => "  " + describe(item)));
  if (project) for (const [file, text] of Object.entries(project.files)) lines.push(`--- ${file}`, text);
  throw new Failure(lines.join("\n"));
}

/** The build never fails inside Tet: no exception, no GAME1099. */
function inside(project: Project, built: Built): void {
  if (built.threw) fail(`The build threw: ${built.threw instanceof Error ? built.threw.stack : String(built.threw)}`, project);
  const internal = built.diagnostics.find(item => item.code === "GAME1099");
  if (internal) fail(`The build failed inside Tet: ${internal.message}`, project, built);
}

/** Whether a diagnostic, or a place it relates to, is in the project's own files, with a line. */
function located(project: Project, item: BrowserDiagnostic): boolean {
  return item.file !== undefined && item.file in project.files && (item.line ?? 0) >= 1;
}

function overlaps(item: BrowserDiagnostic, span: Span | undefined): boolean {
  return !!span && item.file === span.file && item.start !== undefined &&
    item.start < span.end && item.start + Math.max(1, item.length ?? 0) > span.start;
}

const validGames = () => gameArbitrary();

export const neverInside: Property<Game | Mutated> = {
  name: "never-inside",
  says: "the build never fails inside Tet (no exception, no GAME1099), on valid and on mutated games",
  arbitrary: () => fc.oneof(validGames(), mutationArbitrary(validGames(), 1), mutationArbitrary(validGames(), 3)),
  async check(value) {
    const game = "expected" in value ? value.game : value;
    const project = emitProject(game);
    inside(project, await buildProject(project.files));
  },
};

export const validClean: Property<Game> = {
  name: "valid-clean",
  says: "a valid game builds with no error, and every diagnostic points at the game's own files",
  arbitrary: validGames,
  async check(game) {
    const project = emitProject(game);
    const built = await buildProject(project.files);
    inside(project, built);
    if (errors(built).length) fail("A valid game does not build.", project, built);
    if (!built.packageBytes) fail("A valid game built without a package.", project, built);
    for (const item of built.diagnostics) {
      if (!located(project, item)) fail(`A diagnostic has no place in the game's files: ${describe(item)}`, project, built);
      for (const place of item.related ?? []) {
        if (!located(project, place)) fail(`A related place of ${item.code} is not in the game's files: ${describe(place)}`, project, built);
      }
    }
  },
};

/** What a build gives that must not change between builds: the package, its names, its setups, its messages. */
function fingerprint(built: Built): string {
  return JSON.stringify({
    bytes: built.packageBytes ? Buffer.from(built.packageBytes).toString("hex") : undefined,
    names: built.names, setups: built.setups,
    diagnostics: built.diagnostics.map(item => [item.code, item.category, item.file, item.start, item.length, item.message]),
  });
}

export const deterministic: Property<Game> = {
  name: "deterministic",
  says: "building a game twice, the second time in another time zone and environment, gives the same bytes and messages",
  arbitrary: validGames,
  async check(game) {
    const project = emitProject(game);
    const first = await buildProject(project.files);
    inside(project, first);
    const saved = { TZ: process.env.TZ, LANG: process.env.LANG, HOME: process.env.HOME };
    let second: Built;
    try {
      process.env.TZ = "Pacific/Chatham";
      process.env.LANG = "tr_TR.UTF-8";
      process.env.HOME = "/nowhere";
      second = await buildProject(project.files);
    } finally {
      for (const [key, value] of Object.entries(saved)) {
        if (value === undefined) delete process.env[key]; else process.env[key] = value;
      }
    }
    if (fingerprint(first) !== fingerprint(second)) {
      const a = first.packageBytes, b = second.packageBytes;
      const at = a && b ? a.findIndex((byte, i) => byte !== b[i]) : -1;
      fail(`Two builds differ${at >= 0 ? ` (package bytes from ${at})` : ""}: ${a?.length} and ${b?.length} bytes, ` +
        `${first.diagnostics.length} and ${second.diagnostics.length} diagnostics.`, project, second);
    }
  },
};

function checkMutations(mutated: Mutated, project: Project, built: Built): void {
  inside(project, built);
  for (const expected of mutated.expected) {
    const span = project.spans[expected.mark];
    if (!span) fail(`The generator lost the mark of mutation "${expected.kind}".`, project);
    const coded = built.diagnostics.filter(item => (expected.code === "TS" ? item.code.startsWith("TS") : item.code === expected.code) &&
      item.category === expected.category);
    if (!coded.some(item => overlaps(item, span))) {
      const text = project.files[span.file].slice(span.start, span.end);
      fail(`Mutation "${expected.kind}" (\`${text}\`, ${span.file} ${span.start}-${span.end}) gives no ${expected.category} ` +
        `${expected.code} there${coded.length ? `; it is reported elsewhere: ${coded.map(describe).join("; ")}` : ""}.`, project, built);
    }
  }
  const wanted = mutated.expected.filter(item => item.category === "error").length;
  if (errors(built).length < wanted) fail(`${wanted} mistakes, ${errors(built).length} errors.`, project, built);
}

export const mutationReported: Property<Mutated> = {
  name: "mutation-reported",
  says: "a valid game with one known mistake gets that mistake's code, at the place of the mistake",
  arbitrary: () => mutationArbitrary(validGames(), 1),
  async check(mutated) {
    const project = emitProject(mutated.game);
    checkMutations(mutated, project, await buildProject(project.files));
  },
};

/** Stages whose mistakes the build reports all together, in one build. */
const together: readonly Stage[][] = [["types"], ["scan"], ["fields"], ["rules"]];

export const multiError: Property<Mutated> = {
  name: "multi-error",
  says: "k independent mistakes of one stage give k errors, each at its place",
  arbitrary: () => fc.constantFrom(...together).chain(stages =>
    fc.integer({ min: 2, max: 3 }).chain(count => mutationArbitrary(gameArbitrary({ maxClasses: 3 }), count, stages))),
  async check(mutated) {
    const project = emitProject(mutated.game);
    checkMutations(mutated, project, await buildProject(project.files));
  },
};

export interface Played { game: Game; actions: Action[] }

const playedArbitrary = () => gameArbitrary({ differential: true }).chain(game => actionsArbitrary(game).map(actions => ({ game, actions })));

async function playIt(value: Played) {
  const engine = await loadEngineModule();
  if (!engine) throw new Error("The devices' engine is not built: set TET_ENGINE to its tet_simulator.js.");
  const project = emitProject(value.game);
  const built = await buildProject(project.files);
  inside(project, built);
  if (errors(built).length || !built.packageBytes || built.names === undefined) fail("A valid game does not build.", project, built);
  return { project, built, result: play(value.game, value.actions, built.packageBytes, built.names, engine) };
}

export const differential: Property<Played> = {
  name: "differential",
  says: "each device's state on the engine is what the reference interpreter of docs/rules.md says, after every input",
  engine: true,
  arbitrary: playedArbitrary,
  async check(value) {
    const { project, built, result } = await playIt(value);
    if (result.ambiguous) return;
    if (result.mismatches.length) {
      fail(`The engine and the reference differ:\n  ${result.mismatches.slice(0, 5).join("\n  ")}\npresses: ${JSON.stringify(value.actions)}`, project, built);
    }
  },
};

// What the build claims of conditions (docs/compiler.md#what-the-build-tells-of-rules), against the declared ranges
// (by sampling) and against plays (by the reference, which `differential` holds to the engine).

interface Claim {
  code: "GAME1033" | "GAME1020" | "GAME1034";
  item: BrowserDiagnostic;
  cls: Class;
  rule: number;
  /** The arm's path within the rule, `/arm1`, `:2/arm0`; empty for the rule's own condition. */
  arm: string;
}

/** The innermost rule, condition or arm whose mark covers a diagnostic. */
function claimOf(game: Game, project: Project, item: BrowserDiagnostic): Claim | undefined {
  if (!["GAME1033", "GAME1020", "GAME1034"].includes(item.code) || item.start === undefined) return undefined;
  let best: [string, Span] | undefined;
  for (const entry of Object.entries(project.spans)) {
    const [mark, span] = entry;
    if (!/^(rule|pre):/.test(mark) || span.file !== item.file || item.start < span.start || item.start >= span.end) continue;
    if (!best || span.end - span.start < best[1].end - best[1].start) best = entry;
  }
  if (!best) return undefined;
  const match = /^(rule|pre):([^:]+):(\d+)(.*)$/.exec(best[0])!;
  const cls = game.classes.find(c => c.name === match[2]);
  if (!cls) return undefined;
  // An arm's mark is its own condition: "The condition of ..." there is the rule's condition and the arm's together.
  const arm = match[1] === "pre" ? "" : match[4];
  // Two branches side by side make one condition for each pair of their arms, reported at one of the arms: which
  // pair a message names is not known here, so it is not checked.
  if (arm && item.message.startsWith("The condition of") && composed(cls.rules[Number(match[3])].body)) return undefined;
  // An else that is one branch: the build numbers that branch's arms after the outer ones and reports them at the
  // branch (finding F6), so "Arm N" there is one of the inner arms, not the else.
  if (arm.endsWith("/else") && /^Arm \d/.test(item.message) && loneBranchElse(cls.rules[Number(match[3])], arm)) return undefined;
  // A message of an arm that is not at an arm's mark: the claim's place is not known.
  if (!arm && /^Arm \d/.test(item.message)) return undefined;
  return { code: item.code as Claim["code"], item, cls, rule: Number(match[3]), arm };
}

/** Whether the else at the end of an arm's path is one branch. */
function loneBranchElse(rule: Rule, arm: string): boolean {
  const parent = arm.slice(0, -"/else".length);
  let body: Body = rule.body;
  for (const step of parent.matchAll(/(?::(\d+))?\/(arm(\d+)|else)/g)) {
    if (step[1] !== undefined && body.k === "acts") {
      const a = body.acts[Number(step[1])];
      if (a?.k !== "branch") return false;
      body = a.body;
    }
    if (body.k === "acts") return false;
    const acts = step[2] === "else" ? body.otherwise ?? [] : body.arms[Number(step[3])].acts;
    body = acts.length === 1 && acts[0].k === "branch" ? acts[0].body : { k: "acts", acts };
  }
  const tail = /:(\d+)$/.exec(parent);
  if (tail && body.k === "acts") {
    const a = body.acts[Number(tail[1])];
    if (a?.k !== "branch") return false;
    body = a.body;
  }
  if (body.k === "acts") return false;
  return body.otherwise?.length === 1 && body.otherwise[0].k === "branch";
}

/** Whether some list of steps in the body has two branches. */
function composed(body: Body): boolean {
  const lists = body.k === "acts" ? [body.acts] : [...body.arms.map(arm => arm.acts), ...body.otherwise ? [body.otherwise] : []];
  return lists.some(acts => acts.filter(a => a.k === "branch").length > 1 || acts.some(a => a.k === "branch" && composed(a.body)));
}

/** The guards along an arm's path: each level's conditions, the earlier arms' to be false and the arm's to be true. */
function armPath(rule: Rule, path: string): { holds: Pred[]; earlier: Pred[] } | undefined {
  const holds: Pred[] = [], earlier: Pred[] = [];
  let body: Body = rule.body;
  for (const step of path.matchAll(/(?::(\d+))?\/(arm(\d+)|else)/g)) {
    if (step[1] !== undefined && body.k === "acts") {
      const a = body.acts[Number(step[1])];
      if (a?.k !== "branch") return undefined;
      body = a.body;
    }
    if (body.k === "acts") return undefined;
    const branched = body;
    const when = (j: number): Pred => branched.k === "match"
      ? { k: "cmp", field: branched.field, test: "is", rhs: { k: "lit", v: branched.arms[j].value } } : branched.arms[j].when;
    const index = step[2] === "else" ? branched.arms.length : Number(step[3]);
    for (let j = 0; j < index; j++) earlier.push(when(j));
    if (step[2] !== "else") holds.push(when(index));
    const acts = step[2] === "else" ? branched.otherwise ?? [] : branched.arms[index].acts;
    const lone = acts.length === 1 ? acts[0] : undefined;
    body = lone?.k === "branch" ? lone.body : { k: "acts", acts };
  }
  return { holds, earlier };
}

/** What a condition reads, so that sampling gives each a value: fields, params, inputs, time. */
function interpretableOperand(o: Operand): boolean {
  return o.k === "lit" || o.k === "field" || o.k === "param" || o.k === "input" || o.k === "bound" || (o.k === "op" && o.args.every(interpretableOperand));
}
function interpretable(p: Pred): boolean {
  if (p.k === "all") return p.items.every(interpretable);
  if (p.k === "cmp" || p.k === "paramCmp") return interpretableOperand(p.rhs);
  return p.k === "elapsed" || p.k === "key";
}

/** Fields that some rule of the class writes: the others keep their start, which the build may know. */
function written(cls: Class): Set<string> {
  const out = new Set<string>();
  const visit = (value: unknown) => {
    if (Array.isArray(value)) value.forEach(visit);
    else if (value && typeof value === "object") {
      const record = value as Record<string, unknown>;
      if (["write", "raise", "sumAdd", "setKey"].includes(record.k as string) && typeof record.field === "string") out.add(record.field);
      Object.values(record).forEach(visit);
    }
  };
  visit(cls.rules);
  return out;
}

/** A state of the class's fields, params and an input in their declared ranges, biased to the ends and the game's constants. */
function sample(cls: Class, rule: Rule, random: () => number, constants: number[]): { device: Device; inputs: Record<string, number>; time: number } {
  const device = newDevice(structuredClone(cls));
  const writes = written(cls);
  const choose = (min: number, max: number) => {
    const near = constants.filter(c => c >= min && c <= max);
    const roll = random();
    if (roll < 0.15) return min;
    if (roll < 0.3) return max;
    if (roll < 0.55 && near.length) return near[Math.floor(random() * near.length)];
    return min + Math.floor(random() * (max - min + 1));
  };
  for (const field of cls.fields as Field[]) {
    if (!writes.has(field.name) && !(field.kind === "number" && field.setup)) continue;
    const [min, max] = field.kind === "number" ? [field.min, field.max] : field.kind === "flag" ? [0, 1]
      : field.kind === "oneOf" ? [0, field.names.length - 1] : [0, 4294967295];
    device.values.set(field.name, BigInt(choose(min, max)));
  }
  for (const param of device.cls.params) if (param.kind !== "literal") param.value = choose(param.min, param.max);
  const inputs: Record<string, number> = {};
  if (rule.trigger.k === "input") {
    const input = cls.inputs.find(item => item.name === (rule.trigger as { input: string }).input)!;
    for (const v of input.values) inputs[v.name] = choose(v.min, v.max);
  }
  const time = [0, 999, 1000, 3000, 9999, 10_000, 60_000, 10_000_000][Math.floor(random() * 8)];
  return { device, inputs, time };
}

function constantsOf(cls: Class): number[] {
  const out = new Set<number>();
  const visit = (value: unknown) => {
    if (Array.isArray(value)) value.forEach(visit);
    else if (value && typeof value === "object") {
      const record = value as Record<string, unknown>;
      if (record.k === "lit" && typeof record.v === "number") for (const d of [-1, 0, 1]) out.add(record.v + d);
      if (typeof record.value === "number") for (const d of [-1, 0, 1]) out.add(record.value + d);
      Object.values(record).forEach(visit);
    }
  };
  visit(cls);
  return [...out];
}

/** A state in the declared ranges that contradicts a claim, in words; undefined when sampling found none. */
function contradict(claim: Claim, random: () => number): string | undefined {
  const rule = claim.cls.rules[claim.rule];
  if (claim.code === "GAME1033" && (claim.arm ? claim.arm.endsWith("else") : !rule.pre)) return undefined;
  const path = claim.arm ? armPath(rule, claim.arm) : { holds: [], earlier: [] };
  if (!path) return undefined;
  const pre = rule.pre ? [rule.pre] : [];
  const all = [...pre, ...path.holds, ...path.earlier];
  if (!all.every(interpretable)) return undefined;
  const message = claim.item.message;
  const constants = constantsOf(claim.cls);
  for (let i = 0; i < 4000; i++) {
    const { device, inputs, time } = sample(claim.cls, rule, random, constants);
    const holds = (p: Pred) => evalPred(device, device.values, p, { time, inputs });
    const state = () => `${[...device.values].map(([k, v]) => `${k}=${v}`).join(" ")} ${device.cls.params.map(p => `${p.name}=${p.value}`).join(" ")} ` +
      `${Object.entries(inputs).map(([k, v]) => `${k}=${v}`).join(" ")} time=${time}`;
    if (claim.code === "GAME1033") {
      // Always holds: the claimed condition false where the rule, and the arms around, get to test it.
      const tested = claim.arm ? [...pre, ...path.holds.slice(0, -1)] : [];
      const own = claim.arm ? path.holds.at(-1)! : rule.pre!;
      if (tested.every(holds) && path.earlier.every(p => !holds(p)) && !holds(own)) return `it does not hold in ${state()}`;
    } else if (claim.code === "GAME1020" && /never holds|never runs/.test(message)) {
      // Never holds, or never runs: a state where it runs.
      if (claim.arm ? [...pre, ...path.holds].every(holds) && path.earlier.every(p => !holds(p)) : pre.every(holds)) return `it runs in ${state()}`;
    }
  }
  return undefined;
}

/** A tiny deterministic random, so that a check gives the same answer each time it runs. */
function seeded(seed: number): () => number {
  let state = seed >>> 0;
  return () => {
    state = (state + 0x6d2b79f5) >>> 0;
    let t = Math.imul(state ^ (state >>> 15), state | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

export const claimsSound: Property<Played> = {
  name: "claims-sound",
  says: "what the build claims of a condition (GAME1033, GAME1020, GAME1034) holds over the declared ranges and in plays",
  engine: true,
  arbitrary: playedArbitrary,
  async check(value) {
    const { project, built, result } = await playIt(value);
    const claims = built.diagnostics.map(item => claimOf(value.game, project, item)).filter((claim): claim is Claim => claim !== undefined);
    for (const claim of claims) {
      const where = `${claim.cls.name} rule ${claim.rule}${claim.arm ? ` arm ${claim.arm}` : ""}`;
      const found = contradict(claim, seeded(claim.rule * 7919 + claim.arm.length));
      if (found) fail(`${claim.code} "${claim.item.message}" (${where}) is wrong over the declared ranges: ${found}.`, project, built);
      if (result.ambiguous) continue;
      const device = value.game.classes.indexOf(claim.cls);
      const steps = result.steps[device].filter(step => step.rule === claim.rule);
      if (claim.code === "GAME1020" && /never holds|never runs/.test(claim.item.message)) {
        const ran = steps.find(step => step.applied && (!claim.arm || step.arms.some(arm => arm === claim.arm || arm.startsWith(claim.arm + ":"))));
        if (ran) fail(`${claim.code} "${claim.item.message}" (${where}) is wrong: it ran at ${ran.time} ms.\npresses: ${JSON.stringify(value.actions)}`, project, built);
      }
      if (claim.code === "GAME1034") {
        const most = Number(/at most (\d[\d,]*)/.exec(claim.item.message)?.[1].replace(/,/g, "") ?? NaN);
        const count = steps.filter(step => step.applied && (!claim.arm || step.arms.some(arm => arm.startsWith(claim.arm)))).length;
        if (Number.isFinite(most) && count > most) {
          fail(`${claim.code} "${claim.item.message}" (${where}) is wrong: it ran ${count} times.\npresses: ${JSON.stringify(value.actions)}`, project, built);
        }
      }
    }
  },
};

export const properties: readonly Property<any>[] = [neverInside, validClean, deterministic, mutationReported, multiError, differential, claimsSound];
