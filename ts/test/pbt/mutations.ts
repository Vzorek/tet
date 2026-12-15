import fc from "fast-check";
import type { Act, Class, Field, Game, Rule } from "./game-ir.js";

// One known mistake made in a valid game (docs/development.md#property-based-tests-of-the-compiler): the build must
// report it, with its code, at the place it was made. `stage` groups mutations that the build reports together, for the
// test that k mistakes give k errors: the type check, the scan for conditions, the reading of fields, of rules.

export type Stage = "types" | "scan" | "fields" | "rules" | "setup" | "package" | "run";

export interface Expectation {
  kind: string;
  /** `GAME1003`, or `TS` for any TypeScript error. */
  code: string;
  category: "error" | "warning";
  /** The mark whose span the diagnostic overlaps (game-ir.ts). */
  mark: string;
  stage: Stage;
}

interface Mutator {
  kind: string;
  stage: Stage;
  /**
   * A finding of these tests that is not fixed yet: the mistake is left out, so that a run finds what else there is, unless
   * `TET_PBT_KNOWN=1`, or it names the finding (`TET_PBT_KNOWN=F2,F4`). Its saved failure in test/fixtures/pbt/ names the finding too.
   */
  known?: string;
  /** A finding, as `known`, that shows only beside another mistake: then the mistake is left out the same way. */
  knownWithOthers?: string;
  /**
   * Made only alone: a mistake after which the build reads nothing more of the class (its name), or one that moves a
   * field that another mistake's text names.
   */
  alone?: true;
  /** Changes `game` in place, with the mark it chose; undefined when it does not apply to this game. */
  apply(game: Game, choose: (n: number) => number, mark: string): { code: string; category?: "error" | "warning" } | undefined;
}

type NumberField = Extract<Field, { kind: "number" }>;
const numbers = (cls: Class) => cls.fields.filter(f => f.kind === "number") as NumberField[];
const ref = (cls: Class, f: Field) => `${cls.name}.state.${f.scope}.${f.name}`;

function pickClass(game: Game, choose: (n: number) => number, test: (cls: Class) => boolean = () => true): Class | undefined {
  const fitting = game.classes.filter(test);
  return fitting.length ? fitting[choose(fitting.length)] : undefined;
}

/** A plain rule of a class's own (not a transaction's), to mutate. */
function pickRule(cls: Class, choose: (n: number) => number, test: (rule: Rule) => boolean = () => true): Rule | undefined {
  const fitting = cls.rules.filter(rule => !rule.transaction && !rule.raw && test(rule));
  return fitting.length ? fitting[choose(fitting.length)] : undefined;
}

export const mutators: readonly Mutator[] = [
  {
    kind: "start value out of range", stage: "fields",
    apply(game, choose, mark) {
      const cls = pickClass(game, choose, c => numbers(c).some(f => !f.setup && f.max < 4_000_000_000));
      if (!cls) return undefined;
      const fields = numbers(cls).filter(f => !f.setup && f.max < 4_000_000_000);
      const field = fields[choose(fields.length)];
      field.raw = `number({ min: ${field.min}, max: ${field.max} }, ${field.max + 1 + choose(5)})`;
      renameMark(game, `field:${field.name}`, mark);
      return { code: "GAME1003" };
    },
  },
  {
    kind: "min above max", stage: "fields",
    apply(game, choose, mark) {
      const cls = pickClass(game, choose, c => numbers(c).some(f => !f.setup && f.min < f.max));
      if (!cls) return undefined;
      const fields = numbers(cls).filter(f => !f.setup && f.min < f.max);
      const field = fields[choose(fields.length)];
      field.raw = `number({ min: ${field.max}, max: ${field.min} }, ${field.min})`;
      renameMark(game, `field:${field.name}`, mark);
      return { code: "GAME1003" };
    },
  },
  {
    kind: "a class's global state under a partial root", stage: "rules", alone: true,
    apply(game, choose, mark) {
      if (game.root !== "partial") return undefined;
      // A field a transaction moves gets the transaction's own refusal of a global write instead.
      const traded = new Set(game.classes.flatMap(c => c.rules).flatMap(rule =>
        rule.transaction ? [...JSON.stringify(rule).matchAll(/"field":"(\w+)"/g)].map(m => m[1]) : []));
      const movable = (c: Class) => numbers(c).filter(f => !f.setup && !traded.has(f.name));
      const cls = pickClass(game, choose, c => movable(c).length > 0);
      if (!cls) return undefined;
      const fields = movable(cls);
      const field = fields[choose(fields.length)];
      // Every reference names the field's group: move it there, under its own name.
      field.scope = "global";
      renameMark(game, `field:${field.name}`, mark);
      return { code: "GAME1011" };
    },
  },
  {
    kind: "&& on two tests", stage: "scan",
    apply(game, choose, mark) {
      const cls = pickClass(game, choose, c => numbers(c).length > 0);
      if (!cls) return undefined;
      const rule = pickRule(cls, choose, r => r.trigger.k === "button" && r.pre?.k !== "raw");
      if (!rule) return undefined;
      const field = numbers(cls)[choose(numbers(cls).length)];
      rule.pre = { k: "raw", mark, text: `${ref(cls, field)}.atLeast(${field.min}) && ${ref(cls, field)}.atMost(${field.max})` };
      return { code: "GAME1003" };
    },
  },
  {
    kind: "if on a test", stage: "scan",
    apply(game, choose, mark) {
      const cls = pickClass(game, choose, c => numbers(c).length > 0);
      if (!cls) return undefined;
      const field = numbers(cls)[choose(numbers(cls).length)];
      game.extra.push({ mark, text: `if (${ref(cls, field)}.atLeast(1)) ${cls.name}.on("mutated${mark.slice(8)}", ${ref(cls, field)}.set(${field.min}));` });
      return { code: "GAME1003" };
    },
  },
  {
    kind: "duplicate event", stage: "rules",
    apply(game, choose, mark) {
      const cls = pickClass(game, choose, c => c.rules.some(r => r.trigger.k === "button") && numbers(c).length > 0);
      if (!cls) return undefined;
      const rule = pickRule(cls, choose, r => r.trigger.k === "button")!;
      const field = numbers(cls)[0];
      game.extra.push({ mark, text: `${cls.name}.on(${JSON.stringify((rule.trigger as { name: string }).name)}, ${ref(cls, field)}.set(${field.min}));` });
      return { code: "GAME1003" };
    },
  },
  {
    kind: "timer shorter than a second", stage: "rules",
    apply(game, choose, mark) {
      const cls = pickClass(game, choose, c => c.timers.length > 0);
      if (!cls) return undefined;
      const timer = cls.timers[choose(cls.timers.length)];
      cls.rules.push({ trigger: { k: "button", name: `mut${mark.slice(8)}` }, body: { k: "acts", acts: [{ k: "raw", mark, text: `${timer}.start(${100 * (1 + choose(9))})` }] } });
      return { code: "GAME1003" };
    },
  },
  {
    kind: "tick faster than 100 ms", stage: "rules",
    apply(game, choose, mark) {
      const cls = pickClass(game, choose, c => numbers(c).length > 0);
      if (!cls) return undefined;
      const field = numbers(cls)[choose(numbers(cls).length)];
      game.extra.push({ mark, text: `${cls.name}.every(${10 + choose(80)}, ${ref(cls, field)}.add(1));` });
      return { code: "GAME1003" };
    },
  },
  {
    kind: "tick under a second", stage: "package",
    apply(game, choose, mark) {
      const cls = pickClass(game, choose, c => numbers(c).length > 0);
      if (!cls) return undefined;
      const field = numbers(cls)[choose(numbers(cls).length)];
      game.extra.push({ mark, text: `${cls.name}.every(${100 * (1 + choose(9))}, ${ref(cls, field)}.add(1));` });
      return { code: "GAME1025", category: "warning" };
    },
  },
  {
    kind: "input range inverted", stage: "rules",
    apply(game, choose, mark) {
      const cls = pickClass(game, choose, c => numbers(c).length > 0);
      if (!cls) return undefined;
      const field = numbers(cls)[choose(numbers(cls).length)];
      const name = `mut${mark.slice(8)}`;
      game.extra.push({ mark, text: `const ${name} = ${cls.name}.input("${name}", { v: event.u32(${9 + choose(5)}, ${choose(5)}) });` });
      game.extra.push({ text: `${cls.name}.on(${name}, ${ref(cls, field)}.set(${name}.v));` });
      return { code: "GAME1003" };
    },
  },
  {
    kind: "test that no rule uses", stage: "rules",
    apply(game, choose, mark) {
      const cls = pickClass(game, choose, c => numbers(c).length > 0);
      if (!cls) return undefined;
      const field = numbers(cls)[choose(numbers(cls).length)];
      // Finding F5: the build reports only the first of two such tests.
      if (game.extra.some(item => item.text.includes("unused")) && !knownMade("F5")) throw new Conflict();
      game.extra.push({ mark, text: `const unused${mark.slice(8)} = ${ref(cls, field)}.atLeast(1);` });
      return { code: "GAME1003" };
    },
  },
  {
    kind: "exported test that no rule uses, beside a setup file", stage: "rules", known: "F2",
    apply(game, choose, mark) {
      const cls = pickClass(game, choose, c => numbers(c).length > 0);
      if (!cls) return undefined;
      const field = numbers(cls)[choose(numbers(cls).length)];
      game.setup = true;
      if (game.extra.some(item => item.text.includes("unused")) && !knownMade("F5")) throw new Conflict();
      game.extra.push({ mark, text: `export const unused${mark.slice(8)} = ${ref(cls, field)}.atLeast(1);` });
      return { code: "GAME1003" };
    },
  },
  {
    kind: "timer that nothing starts", stage: "rules", knownWithOthers: "F4",
    apply(game, choose, mark) {
      const cls = pickClass(game, choose, c => numbers(c).length > 0);
      if (!cls) return undefined;
      const field = numbers(cls)[choose(numbers(cls).length)];
      const name = `idle${mark.slice(8)}`;
      game.extra.push({ mark, text: `const ${name} = ${cls.name}.timer("${name}");` });
      game.extra.push({ text: `${cls.name}.on(${name}, ${ref(cls, field)}.set(${field.min}));` });
      return { code: "GAME1003" };
    },
  },
  {
    kind: "Math.random in the definition", stage: "run",
    apply(game, choose, mark) {
      game.extra.push({ mark, text: `export const roll${mark.slice(8)} = Math.random();` });
      return { code: "GAME1003" };
    },
  },
  {
    kind: "Date.now in the definition", stage: "run",
    apply(game, choose, mark) {
      game.extra.push({ mark, text: `export const now${mark.slice(8)} = Date.now();` });
      return { code: "GAME1003" };
    },
  },
  {
    kind: "process.env in the definition", stage: "run",
    apply(game, choose, mark) {
      game.extra.push({ mark, text: `export const env${mark.slice(8)} = (globalThis as any).process.env.HOME;` });
      return { code: "GAME1003" };
    },
  },
  {
    kind: "a loop that does not finish", stage: "run",
    apply(game, choose, mark) {
      game.extra.push({ mark, text: `for (let i = 0; i >= 0; i = (i + 1) % ${2 + choose(5)}) {}` });
      return { code: "GAME1003" };
    },
  },
  {
    kind: "unknown field", stage: "types",
    apply(game, choose, mark) {
      const cls = pickClass(game, choose, c => numbers(c).length > 0);
      if (!cls) return undefined;
      const field = numbers(cls)[choose(numbers(cls).length)];
      game.extra.push({ mark, text: `${cls.name}.on("mut${mark.slice(8)}", ${cls.name}.state.local.nope${choose(100)}.set(${field.min}));` });
      return { code: "TS" };
    },
  },
  {
    kind: "class name with a space", stage: "fields", alone: true,
    apply(game, choose, mark) {
      const cls = game.classes[choose(game.classes.length)];
      cls.label = `bad ${cls.name}`;
      renameMark(game, `class:${cls.name}`, mark);
      return { code: "GAME1003" };
    },
  },
  {
    kind: "duplicate class name", stage: "fields", alone: true,
    apply(game, choose, mark) {
      const cls = game.classes[choose(game.classes.length)];
      game.extra.push({ mark, text: `export const twin = deviceClass({ name: "${cls.name}", state: { local: { twinField: number({ min: 0, max: 1 }, 0) } } });` });
      game.extra.push({ text: `twin.on("twinEvent", twin.state.local.twinField.set(1));` });
      game.extraClasses = [...game.extraClasses ?? [], "twin"];
      return { code: "GAME1003" };
    },
  },
  {
    kind: "setup value out of range", stage: "setup",
    apply(game, choose, mark) {
      const cls = pickClass(game, choose, c => c.params.some(p => p.kind === "setup" && p.max < 4_000_000_000));
      if (!cls) return undefined;
      const params = cls.params.filter(p => p.kind === "setup" && p.max < 4_000_000_000);
      const param = params[choose(params.length)];
      param.value = param.max + 1 + choose(3);
      game.setup = true;
      renameMark(game, `setup:${cls.name}`, mark);
      return { code: "GAME1024" };
    },
  },
  {
    kind: "a card's link for a device class", stage: "types",
    apply(game, choose, mark) {
      const index = choose(game.classes.length);
      const cls = game.classes[index];
      game.setup = true;
      cls.link = `linked${index}.linkByUid("0a0b0c0d0e0f", {});`;
      renameMark(game, `setup:${cls.name}`, mark);
      return { code: "TS" };
    },
  },
  {
    kind: "invariant that never holds", stage: "package",
    apply(game, choose, mark) {
      if (game.root !== "full") return undefined;
      const cls = pickClass(game, choose, c => numbers(c).length > 0);
      if (!cls) return undefined;
      const field = numbers(cls)[choose(numbers(cls).length)];
      game.invariants.push({ k: "raw", mark, text: `invariant("never${mark.slice(8)}", total(${ref(cls, field)}).atMost(-${1 + choose(9)}))` });
      return { code: "GAME1035" };
    },
  },
  {
    kind: "tet-ignore of an unknown code", stage: "package",
    apply(game, choose, mark) {
      game.extra.push({ mark, text: `// tet-ignore GAME${1100 + choose(800)} for no reason` });
      return { code: "GAME1090", category: "warning" };
    },
  },
];

/** Whether the mistakes of a finding not fixed yet are made: `TET_PBT_KNOWN=1` for all, or a list of findings. */
function knownMade(finding: string): boolean {
  const known = process.env.TET_PBT_KNOWN ?? "";
  return known === "1" || known.split(",").includes(finding);
}

/** Two mutations of one place: they are not independent, and the pair is not made. */
class Conflict extends Error {}

/** Names a mark the emitter gives (a field's, a class's, a setup line's) by the mutation's. */
function renameMark(game: Game, from: string, to: string): void {
  if (game.renames?.[from]) throw new Conflict();
  game.renames = { ...game.renames, [from]: to };
}

export interface Mutated { game: Game; expected: Expectation[] }

/** Applies `count` mutations, each its own kind's from `stages` if given, to a copy of `game`. */
export function mutate(game: Game, picks: readonly number[], kinds: readonly number[], stages?: readonly Stage[]): Mutated | undefined {
  const copy = structuredClone(game);
  const expected: Expectation[] = [];
  let at = 0;
  const choose = (n: number) => picks[at++ % picks.length] % n;
  const pool = mutators.filter(m => (!stages || stages.includes(m.stage)) && (!m.known || knownMade(m.known)) &&
    (!m.alone || kinds.length === 1) && (!m.knownWithOthers || kinds.length === 1 || knownMade(m.knownWithOthers)));
  for (const [i, kind] of kinds.entries()) {
    const mutator = pool[kind % pool.length];
    const mark = `mutation${i}`;
    let result: ReturnType<Mutator["apply"]>;
    try {
      result = mutator.apply(copy, choose, mark);
    } catch (error) {
      if (error instanceof Conflict) return undefined;
      throw error;
    }
    if (!result) return undefined;
    expected.push({ kind: mutator.kind, code: result.code, category: result.category ?? "error", mark, stage: mutator.stage });
  }
  return { game: copy, expected };
}

/** A valid game with one mutation: the game arbitrary's value, the mutation's choices. */
export function mutationArbitrary(games: fc.Arbitrary<Game>, count = 1, stages?: readonly Stage[]): fc.Arbitrary<Mutated> {
  const choices = fc.tuple(fc.array(fc.nat(), { minLength: 8, maxLength: 8 }), fc.array(fc.nat(), { minLength: count, maxLength: count }));
  // A choice that does not apply to the game tries the next kinds in turn, rather than being filtered out: a filter
  // would draw the same game from fc.gen() again, and could go on for ever on a game no choice of its stages fits.
  const firstThatApplies = (game: Game, picks: number[], kinds: number[]) => {
    for (let turn = 0; turn < mutators.length; turn++) {
      const mutated = mutate(game, picks, kinds.map(kind => kind + turn), stages);
      if (mutated) return mutated;
    }
    return undefined;
  };
  return games.chain(game => choices.map(([picks, kinds]) => firstThatApplies(game, picks, kinds)))
    .filter((mutated): mutated is Mutated => mutated !== undefined);
}
