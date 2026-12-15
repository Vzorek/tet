// The authoring API's implementation (games/authoring.d.ts declares its types): the build runs a game's definition
// against it, and it records what the definition built. Each function and method returns a record of its call, its
// kind, arguments and receiver, and where it was called; registrations are also kept in order in the trace. Nothing
// is checked here but what only a call can tell (a timer's unit): the class reader (device-class.ts) judges the records.
// See docs/compiler.md. Uses no Node API: Studio's worker runs it too.

/** The key of a record's call on every value the API returns. */
const callKey = Symbol("tet.call");
/** The key of a reference's description: a field, a capture or the device's own id. */
const refKey = Symbol("tet.ref");

/** One call of the API: `kind` names its method as `Interface.method` (or its function), as authoring.d.ts declares it. */
export interface Call {
  readonly kind: string;
  readonly args: readonly unknown[];
  /** The value whose method was called: a field handle, a class, a chain, a binding. */
  readonly owner?: unknown;
  /** Where it was called: the stack when it was made, mapped to the game's source by definition.ts. */
  readonly site: Error;
  /** What an `onEnter` or `onLeave` callback returned when the build called it, or the `run(...)` given instead: the encounter's action. */
  returned?: unknown;
}

/**
 * What a handle stands for. A neighbor binding's `id` is its capture named "id"; `data` captures are a
 * timeline event's. A field's `cls` is its class, or the `defineGame` value for a game-wide one; `classId` is a
 * class's `id` (`self.id`, or the neighbor's in an encounter meeting that class, by the class's own name).
 */
export type Ref =
  | { readonly kind: "field"; readonly cls: object; readonly section: "params" | "state" | "physical"; readonly name: string;
      /** A field of an entry of a `keyed` or `indexed` value of the game: the key `get` was given, or the name it was read by. */
      readonly entry?: { readonly key: unknown } }
  | { readonly kind: "name"; readonly names: object; readonly index: number }
  | { readonly kind: "classId"; readonly cls: object }
  | { readonly kind: "capture"; readonly binding: object; readonly name: string; readonly data?: boolean }
  | { readonly kind: "neighborValue"; readonly binding: object; readonly name: string }
  /** An entry of a transaction's offer or answer (`t.offer.gold`), `transaction` the chain's first record. */
  | { readonly kind: "message"; readonly transaction: object; readonly message: "offer" | "answer"; readonly name: string }
  | { readonly kind: "self" };

/** What the build says where the definition decides on a framework value as it runs (definition.ts). */
export const decidedMessage = "A condition on game state is decided on the device, but this is decided once, when the build runs the " +
  "definition: use guards or match.";
/** The key, on such an error, of the index of the condition the build wrapped (closures.ts), or -1 for none. */
const decidedKey = Symbol("tet.decided");

/** Of an error the run threw where the definition decided on a framework value: the wrapped condition's index, or -1. */
export function decidedAt(error: unknown): number | undefined {
  return typeof error === "object" && error !== null ? (error as { [decidedKey]?: number })[decidedKey] : undefined;
}

/** A check the API makes as it is called, which the reader reports at `site` (argument `arg`). */
export interface Problem { readonly site: Error; readonly arg: number; readonly message: string }

/** What one run of a definition made, in call order. */
export interface Trace {
  /** Every call. */
  readonly calls: Call[];
  /** Declarations that return nothing or are kept by name: registrations, reactions and the like. */
  readonly statements: Call[];
  /** The device classes, in construction order. */
  readonly classes: object[];
  readonly problems: Problem[];
  /** Calls made after the run returned (a promise callback, a timer); they are kept out of the rest of the trace. */
  readonly late: Call[];
}

export function callOf(value: unknown): Call | undefined {
  return typeof value === "object" && value !== null ? (value as { [callKey]?: Call })[callKey] : undefined;
}

/** The game a project declares none of: what `defineGame({})` makes, as if at `site`. */
export function emptyGame(site: Error): object {
  return Object.defineProperty({}, callKey, { value: { kind: "defineGame", args: [{}], site } satisfies Call });
}

export function refOf(value: unknown): Ref | undefined {
  return typeof value === "object" && value !== null ? (value as { [refKey]?: Ref })[refKey] : undefined;
}

/** Methods of a handle by name, each made as the record of its kind. */
type Methods = Record<string, string>;

const u32Reads: Methods = {
  atLeast: "ReadableU32Field.atLeast", atMost: "ReadableU32Field.atMost", is: "ReadableU32Field.is", isNot: "ReadableU32Field.isNot",
};
const u32Writes: Methods = {
  set: "U32Field.set", add: "U32Field.add", subtract: "U32Field.subtract", subtractClamped: "U32Field.subtractClamped",
  addClamped: "U32Field.addClamped",
};
const deviceMethods: Methods = {
  set: "DeviceField.set", clear: "DeviceField.clear", is: "DeviceField.is", isNot: "DeviceField.isNot",
  present: "DeviceField.present", absent: "DeviceField.absent",
};
/** A value of the game's methods by its codec's kind (docs/state.md). */
const sharedMethods: Record<string, Methods> = {
  Flag: { raise: "SharedValue.raise" }, Sum: { add: "SharedValue.add" }, Bounded: { add: "SharedValue.add", subtract: "SharedValue.subtract" },
  Max: { max: "SharedValue.max" }, Min: { min: "SharedValue.min" }, Latest: { set: "SharedValue.set" },
};
/** The types of state, as docs/state.md names them. */
export const stateTypes = ["number", "oneOf", "device", "ring", "stack", "array", "log", "time", ...Object.keys(sharedMethods), "keyed", "indexed"];
const sharedReads: Methods = { atLeast: "SharedValue.atLeast", atMost: "SharedValue.atMost" };
const elementMethods: Methods = {
  atLeast: "ReadableU32Field.atLeast", atMost: "ReadableU32Field.atMost", is: "ElementValue.is", isNot: "ElementValue.isNot",
  inBits: "ElementValue.inBits", notInBits: "ElementValue.notInBits",
};
const observed: Methods = { atLeast: "ObservedValue.atLeast" };
const stale: Methods = { atLeast: "ObservedValue.atLeast", heardWithin: "Stale.heardWithin" };

/** A class's link calls in a setup file (setup-file.ts). */
const materializedMethods: Methods = Object.fromEntries(
  ["linkByName", "linkByMac", "linkByColour", "linkByMarking", "linkByMarker", "linkByUid", "linkManually"]
    .map(name => [name, `Materialized.${name}`]));

/** How many stack frames a call site keeps: the call, and the helpers that led to it. */
const siteFrames = 32;

/**
 * An `Error` at the caller, its stack formatted now: with V8's own format and enough frames, whatever the definition set
 * `Error.stackTraceLimit` or `Error.prepareStackTrace` to.
 */
export function siteError(): Error {
  const errorClass = Error as { stackTraceLimit?: number; prepareStackTrace?: unknown };
  const limit = errorClass.stackTraceLimit, prepare = errorClass.prepareStackTrace;
  errorClass.stackTraceLimit = siteFrames;
  errorClass.prepareStackTrace = undefined;
  try {
    const site = new Error();
    void site.stack;
    return site;
  } finally {
    errorClass.stackTraceLimit = limit;
    errorClass.prepareStackTrace = prepare;
  }
}

/** Calls that declare a part of the game besides the statements: refused, as those are, in an encounter's callback. */
const declarations = new Set(["DeviceClass", "defineGame", "definePackage"]);

export interface Authoring {
  api: Record<string, unknown>;
  trace: Trace;
  /** Calls each encounter's callback, once the definition has run. */
  runCallbacks(): void;
  /** The encounter whose callback is running, or threw. */
  running(): Call | undefined;
  /** Ends the run: the definition runs synchronously, and what it calls after it returned goes to `trace.late`. */
  close(): void;
  /**
   * Refuses a framework value where the run decides on it, during the run: throws, and keeps, an error at the caller,
   * `condition` the index of the wrapped condition (closures.ts) it was tested in, if any.
   */
  decide(value: unknown, condition?: number): void;
  /** What `decide` threw, also what the definition caught. */
  readonly decided: readonly Error[];
}

/** A new authoring API and the trace it records into. */
export function createAuthoring(): Authoring {
  const trace: Trace = { calls: [], statements: [], classes: [], problems: [], late: [] };
  let closed = false;
  let running: Call | undefined;
  const callbacks: { call: Call; run(): unknown }[] = [];
  const decided: Error[] = [];

  function decide(value: unknown, condition = -1): void {
    if (closed || (!callOf(value) && !refOf(value))) return;
    const error = siteError();
    error.message = decidedMessage;
    Object.defineProperty(error, decidedKey, { value: condition });
    decided.push(error);
    throw error;
  }

  /** Where the definition is: in a callback, also where its encounter was registered, as if it had been called there. */
  function here(): Error {
    const site = siteError();
    if (running) site.stack = `${site.stack}\n${running.site.stack}`;
    return site;
  }

  /** A record of a call: `target` (new by default) gets the call under its key and `methods` as recording methods. */
  function record<T extends object>(kind: string, args: readonly unknown[], owner?: unknown, methods: Methods = {},
    target: T = {} as T, statement = false): T {
    const call: Call = { kind, args: [...args], ...(owner !== undefined ? { owner } : {}), site: here() };
    Object.defineProperty(target, callKey, { value: call });
    withMethods(target, methods);
    if (closed) {
      trace.late.push(call);
      return target;
    }
    if (running && (statement || declarations.has(kind))) {
      const name = kind === "DeviceClass" ? "deviceClass" : kind.split(".").pop()!;
      trace.problems.push({ site: call.site, arg: -1, message: `${name} declares a part of the game, and an encounter's callback ` +
        "only returns the encounter's action: call it outside the callback." });
      return target;
    }
    trace.calls.push(call);
    if (statement) trace.statements.push(call);
    return target;
  }

  /** The names of each `oneOf` field's handle. */
  const oneOfNames = new WeakMap<object, unknown>();

  /** A name of a `oneOf`'s literal list as its place in it; anything else as it is, which the build checks. */
  function placeOf(names: unknown, value: unknown): unknown {
    if (typeof value !== "string") return value;
    const place = Array.isArray(names) ? names.indexOf(value) : -1;
    if (place < 0) {
      trace.problems.push({ site: here(), arg: 0, message: Array.isArray(names)
        ? `"${value}" is none of ${names.join(", ")}.` : `"${value}" names no name of a list the setup gives: use the list's names[i].` });
    }
    return place < 0 ? value : place;
  }

  function withMethods<T extends object>(target: T, methods: Methods): T {
    // Every record and handle stands for what the devices decide: one turned into a number or a string as the definition
    // runs (a comparison, arithmetic, a template, a key) is refused, whatever its type said.
    if (!Object.hasOwn(target, Symbol.toPrimitive)) {
      Object.defineProperty(target, Symbol.toPrimitive, { value: (hint: string) => {
        decide(target);
        return hint === "number" ? NaN : "[object Object]";
      } });
    }
    for (const [name, kind] of Object.entries(methods)) {
      Object.defineProperty(target, name, { value: (...args: unknown[]) => record(kind, args, target), enumerable: false });
    }
    return target;
  }

  function handle(ref: Ref, methods: Methods = {}, extra: Record<string, unknown> = {}): object {
    const target = Object.defineProperty({ ...extra }, refKey, { value: ref });
    return withMethods(target, methods);
  }

  /**
   * A chain of `guards` or `match`, with the methods that make it longer: each is a new chain, whose call's receiver is
   * the one before. One after `else`, which its type lacks, is recorded for the reader to refuse.
   */
  function arms(chain: object, names?: unknown): object {
    for (const name of ["when", "else"]) {
      Object.defineProperty(chain, name, { value: (...args: unknown[]) =>
        arms(record(`Arms.${name}`, name === "when" && names !== undefined ? [placeOf(names, args[0]), ...args.slice(1)] : args, chain), names) });
    }
    return chain;
  }

  /**
   * A class met at a range (`charger.near`), or narrowed by `where`: a binding of its nearest device that matches, with its
   * `id` and `state`, and the aggregates of all those in reach.
   */
  function reach(kind: string, args: unknown[], owner: object): object {
    const target = record(kind, args, owner, {}, {} as Record<string, unknown>);
    bindNeighbor(target);
    if (kind === "Reach") {
      Object.defineProperty(target, "where", { value: (...tests: unknown[]) => reach("Reach.where", tests, target) });
    }
    for (const name of ["max", "sum", "count"]) {
      Object.defineProperty(target, name, { value: (...fields: unknown[]) =>
        record(`Reach.${name}`, fields, target, { ...u32Reads, heardWithin: "Stale.heardWithin" }) });
    }
    return target;
  }

  /**
   * Every device of a class heard of (`artefact.all`), or those whose global values pass `where`: a condition that one
   * does, and the `count()`, `sum`, `max` and `min` of them, tested with `atLeast` and `atMost`.
   */
  function everyone(kind: string, args: unknown[], owner: object): object {
    const target = record(kind, args, owner, {}, {} as Record<string, unknown>);
    if (kind === "Everyone") {
      Object.defineProperty(target, "where", { value: (...tests: unknown[]) => everyone("Everyone.where", tests, target) });
    }
    for (const name of ["count", "sum", "max", "min"]) {
      Object.defineProperty(target, name, { value: (...fields: unknown[]) =>
        record(`Everyone.${name}`, fields, target, { atLeast: "DeviceCount.atLeast", atMost: "DeviceCount.atMost" }) });
    }
    return target;
  }

  const kindOf = (value: unknown) => callOf(value)?.kind;
  const plain = (value: unknown): value is Record<string, unknown> =>
    typeof value === "object" && value !== null && !Array.isArray(value) && !callOf(value) && !refOf(value) &&
    (Object.getPrototypeOf(value) === Object.prototype || Object.getPrototypeOf(value) === null);

  /** A container element (`at`, `last`): tested as a number, or as a device id in a container of ids. */
  function element(kind: string, args: unknown[], owner: object, device: boolean): object {
    return record(kind, args, owner, device ? { is: "DeviceField.is", isNot: "DeviceField.isNot" } : elementMethods);
  }

  /**
   * A state, params or physical field's handle, with the methods its codec gives it. Under them it has a number field's
   * methods, which its type may lack: a definition that casts a handle to another field type calls them, and the
   * analyzer refuses what they record, as it refuses that call's kind on the field.
   */
  function field(cls: object, section: "params" | "state" | "physical", name: string, codec: unknown, scope?: string,
    entry?: { key: unknown }): object {
    const ref: Ref = { kind: "field", cls, section, name, ...entry ? { entry } : {} };
    const factory = kindOf(codec)?.replace(/^state\./, "") ?? "";
    // A neighborhood field of the class an encounter meets is the neighbor's, heard at a time (device-class.ts).
    const heard: Methods = section === "state" && scope === "neighborhood" ? { heardWithin: "Stale.heardWithin" } : {};
    const own = (item: Ref, methods: Methods) => handle(item, { ...u32Reads, ...u32Writes, ...heard, ...methods });
    // A number's declared limits, `field.min` and `field.max`: numbers the build fixes (docs/rules.md#arithmetic).
    // A range the definition spells is the number itself; else the build finds it from the field.
    const range = callOf(codec)?.args[0] as { min?: unknown; max?: unknown } | undefined;
    const limit = (target: object, name: "min" | "max") => typeof range === "object" && range !== null &&
      typeof range[name] === "number" ? range[name] : record(`U32Field.${name}`, [], target);
    const limits = (target: object): object => Object.defineProperties(target, {
      min: { get: () => limit(target, "min"), enumerable: false },
      max: { get: () => limit(target, "max"), enumerable: false },
    });
    if (section !== "state") {
      return limits(own(ref, section === "params" && ["setup.Flag", "runtime.Flag"].includes(kindOf(codec) ?? "") ? {} : u32Reads));
    }
    if (kindOf(cls) === "defineGame" && scope === "global") {
      if (factory in sharedMethods) return handle(ref, { ...sharedReads, ...sharedMethods[factory] });
      if (factory === "keyed" || factory === "indexed") return nested(cls, name, codec);
    }
    switch (factory) {
      case "oneOf": {
        // A name of its literal list stands for its place in it, which the build sees; a key of its list is one already.
        const target = handle(ref, Object.fromEntries(Object.entries({ ...u32Reads, ...u32Writes, ...heard })
          .filter(([method]) => !["is", "isNot", "set"].includes(method))));
        const names = callOf(codec)!.args[0];
        oneOfNames.set(target, names);
        for (const [method, kind] of [["is", "ReadableU32Field.is"], ["isNot", "ReadableU32Field.isNot"], ["set", "U32Field.set"]]) {
          Object.defineProperty(target, method, { value: (...args: unknown[]) =>
            record(kind, [placeOf(names, args[0]), ...args.slice(1)], target), enumerable: false });
        }
        return target;
      }
      case "device": return own(ref, deviceMethods);
      case "Flag": return own(ref, { raise: "FlagField.raise" });
      case "Sum": return own(ref, { add: "CounterField.add" });
      case "ring": case "stack": case "array": {
        const device = kindOf(callOf(codec)!.args[1]) === "state.device";
        const target = own(ref, factory === "array" ? { set: "ArrayField.set" }
          : { append: "ListField.append", pop: "ListField.pop", clear: "ListField.clear" });
        return Object.defineProperties(target, {
          size: { value: (...args: unknown[]) => record("ContainerField.size", args, target, u32Reads) },
          at: { value: (...args: unknown[]) => element("ContainerField.at", args, target, device) },
          last: { value: (...args: unknown[]) => element("ContainerField.last", args, target, device) },
          has: { value: (...args: unknown[]) => record("ContainerField.has", args, target) },
        });
      }
      case "log": {
        // A record element's fields are element values of their own (`visits.last().where`).
        const fields = Object.keys(plain(callOf(codec)!.args[1]) ? callOf(codec)!.args[1] as object : {});
        const target = own(ref, { pop: "ListField.pop", clear: "ListField.clear" });
        // A oneOf field of the record takes a name of its literal list as its place.
        const given = callOf(codec)!.args[1] as Record<string, unknown>;
        Object.defineProperty(target, "append", { enumerable: false, value: (value: unknown) => record("ListField.append",
          [plain(value) ? Object.fromEntries(Object.entries(value).map(([name, item]) => [name,
            kindOf(given?.[name]) === "state.oneOf" ? placeOf(callOf(given[name])!.args[0], item) : item])) : value], target) });
        const recordOf = (kind: string, args: unknown[]) => {
          const item = record(kind, args, target);
          for (const name of fields) {
            Object.defineProperty(item, name, { value: record("RecordElement.field", [name], item, elementMethods), enumerable: false });
          }
          return item;
        };
        return Object.defineProperties(target, {
          size: { value: (...args: unknown[]) => record("ContainerField.size", args, target, u32Reads) },
          at: { value: (...args: unknown[]) => recordOf("ContainerField.at", args) },
          last: { value: (...args: unknown[]) => recordOf("ContainerField.last", args) },
        });
      }
      default: return limits(own(ref, { ...u32Reads, ...u32Writes }));
    }
  }

  /**
   * A `keyed` or `indexed` value of the game: `get(key)` gives an entry, whose fields are handles named
   * `<value>.<field>` with the key; a `keyed` one of fixed names also has an entry under each name.
   */
  function nested(cls: object, name: string, codec: unknown): object {
    const [fields, keys] = callOf(codec)!.args;
    const entry = (key: unknown) => Object.fromEntries(Object.entries(codecs(fields))
      .map(([item, inner]) => [item, field(cls, "state", `${name}.${item}`, inner, "global", { key })]));
    const out: Record<string, unknown> = {};
    if (Array.isArray(keys)) for (const key of keys) if (typeof key === "string" && key !== "get") out[key] = entry(key);
    Object.defineProperty(out, "get", { value: (key: unknown) => entry(key), enumerable: false });
    return out;
  }

  /** `setup.names(...)`: a list of names the setup gives; `names[i]` stands for the name at `i`. */
  function names(...args: unknown[]): object {
    const list = record("setup.names", args);
    return new Proxy(list, {
      get: (target, key, receiver) => typeof key === "string" && /^(0|[1-9][0-9]*)$/.test(key)
        ? handle({ kind: "name", names: list, index: Number(key) }) : Reflect.get(target, key, receiver),
    });
  }

  /** The codecs a plain object names, or none. */
  const codecs = (value: unknown): Record<string, unknown> => plain(value) ? value : {};

  /** One capture of a binding: a recorded read can be tested, a list indexed; `data` captures are a declaration's. */
  function capture(binding: object, name: string, spec: unknown, data = false): object {
    const ref: Ref = { kind: "capture", binding, name, ...data ? { data } : {} };
    const kind = kindOf(spec) ?? "";
    if (kind === "observe.global") return handle(ref, observed);
    if (kind.startsWith("Reach.")) return handle(ref, stale);
    if (kind.endsWith(".list")) {
      const target = handle(ref, {}, {});
      return Object.defineProperties(target, {
        at: { value: (...args: unknown[]) => record("CapturedList.at", args, target) },
        length: { value: callOf(spec)!.args[0], enumerable: false },
      });
    }
    return handle(ref);
  }

  function captures(binding: object, specs: unknown, data = false): object {
    const result: Record<string, unknown> = {};
    if (plain(specs)) for (const [name, spec] of Object.entries(specs)) result[name] = capture(binding, name, spec, data);
    return result;
  }

  /** `seconds(n)` and `minutes(n)` are numbers; a bad `n` is reported where it was given. */
  function duration(name: "seconds" | "minutes", unit: number) {
    return (...args: unknown[]): number => {
      const site = here();
      const most = Math.floor(0xffff_ffff / unit);
      const n = args[0];
      if (args.length !== 1) trace.problems.push({ site, arg: -1, message: `${name} requires 1 arguments.` });
      else if (typeof n !== "number" || !Number.isInteger(n) || n < 0 || n > most) {
        trace.problems.push({ site, arg: 0, message: `The timer duration in ${name} must be a literal integer from 0 through ${most}.` });
      }
      return (n as number) * unit;
    };
  }

  const codec = (kind: string, names: readonly string[]) =>
    Object.fromEntries(names.map(name => [name, (...args: unknown[]) => record(`${kind}.${name}`, args)]));

  class DeviceClass {
    readonly params: Record<string, unknown> = {};
    /** By group, then name. */
    readonly state: Record<string, Record<string, object>> = {};
    readonly physical: Record<string, object> = {};

    constructor(kind: "DeviceClass" | "defineGame", args: unknown[]) {
      record(kind, args, undefined, {}, this);
      if (!closed && !running) trace.classes.push(this);
      const sections = codecs(args[0]);
      for (const [group, items] of Object.entries(codecs(sections.state))) {
        this.state[group] = Object.fromEntries(Object.entries(codecs(items))
          .map(([name, item]) => [name, field(this, "state", name, item, group)]));
      }
      for (const section of ["params", "physical"] as const) {
        for (const [name, item] of Object.entries(codecs(sections[section]))) {
          // A `literal.number` is the number itself, wherever it is read.
          this[section][name] = typeof item === "number" ? item : field(this, section, name, item);
        }
      }
    }

    /** This device's id: `self.id` in an encounter's callback, or the neighbor's when the encounter meets this class. */
    get id(): object { return handle({ kind: "classId", cls: this }); }
    get touch(): object { return reach("Reach", ["touch"], this); }
    get near(): object { return reach("Reach", ["near"], this); }
    get far(): object { return reach("Reach", ["far"], this); }
    get all(): object { return everyone("Everyone", [], this); }

    on(...args: unknown[]): object { return rule("DeviceClass.on", args, this); }
    every(...args: unknown[]): object { return rule("DeviceClass.every", args, this); }
    onEnter(...args: unknown[]): void { encounter("DeviceClass.onEnter", args, this); }
    onLeave(...args: unknown[]): void { encounter("DeviceClass.onLeave", args, this); }
    provisions(...args: unknown[]): void { record("DeviceClass.provisions", args, this, {}, {}, true); }
    invariant(...args: unknown[]): void { record("DeviceClass.invariant", args, this, {}, {}, true); }
    timer(...args: unknown[]): object {
      return record("DeviceClass.timer", args, this, { start: "Timer.start", cancel: "Timer.cancel" }, {}, true);
    }

    input(...args: unknown[]): object {
      const input = record("DeviceClass.input", args, this, {}, {}, true);
      return Object.assign(input, captures(input, args[1]));
    }

    timelineEvent(...args: unknown[]): object { return message("TimelineEvent", "DeviceClass.timelineEvent", args, this); }
    request(...args: unknown[]): object { return message("Request", "DeviceClass.request", args, this); }
  }

  /** `cls.on(...)` or `cls.every(...)`, whose conditions chain after it, each recorded with the rule as its owner. */
  function rule(kind: string, args: unknown[], owner: object): object {
    const target = record(kind, args, owner, {}, {}, true);
    for (const name of ["precondition", "postcondition"]) {
      Object.defineProperty(target, name, { value: (...conditions: unknown[]) => {
        record(`Rule.${name}`, conditions, target, {}, {}, true);
        return target;
      } });
    }
    return target;
  }

  /**
   * A timeline event or a request type: its data, and `send`. A timeline event also has its `start` and `end`, which
   * classes react to, and `active` and `inactive`, tests of whether one is underway (docs/sessions.md#lasting-events):
   * the reader refuses them of one that does not last.
   */
  function message(type: string, kind: string, args: unknown[], owner: object): object {
    const methods: Methods = type === "TimelineEvent"
      ? { send: `${type}.send`, active: "TimelineEvent.active", inactive: "TimelineEvent.inactive" } : { send: `${type}.send` };
    const target = record(kind, args, owner, methods, {} as Record<string, unknown>, true);
    target.data = captures(target, args[1], true);
    if (type === "TimelineEvent") {
      for (const name of ["start", "end"]) {
        let made: object | undefined;
        Object.defineProperty(target, name, { get: () => made ??= record(`TimelineEvent.${name}`, [], target), enumerable: false });
      }
    }
    return target;
  }

  /**
   * `cls.onEnter(other, (self, other) => action)`: recorded, and its callback called once, when the definition has run
   * (`runCallbacks`), its return kept as the encounter's action (docs/rules.md); an
   * action in its place, which names the neighbor by its class, is the action already.
   * `self` is this class, the second parameter this encounter's binding, so that its handles mean nothing in another
   * rule. An `onLeave`'s neighbor records its reads too, so that the reader refuses them (GAME1018) rather than the run
   * failing on them.
   */
  function encounter(kind: string, args: unknown[], owner: object): void {
    const binding = record(kind, args, owner, {}, {} as Record<string, unknown>, true);
    if (closed || running) return;
    const call = callOf(binding)!;
    bindNeighbor(binding);
    const callback = args[1];
    if (typeof callback !== "function") call.returned = callback;
    else callbacks.push({ call, run: () => callback(owner, binding) });
  }

  /** The `id` and `state` of a neighbor binding. */
  function bindNeighbor(binding: Record<string, unknown>): void {
    binding.id = handle({ kind: "capture", binding, name: "id" });
    binding.state = new Proxy({}, {
      // The call it belongs to marks it as no plain data, which a JS callback could take.
      get: (_, name) => typeof name === "string" ? handle({ kind: "neighborValue", binding, name }, stale)
        : name === callKey ? callOf(binding) : undefined,
    });
  }

  /**
   * `transaction({ onPart }).request(...).response(...)`: an action, longer with each call, as `arms`; which neighbor it is
   * with is its rule's (device-class.ts `startTransaction`). `offer` and `answer`, the entries of its two messages as
   * its options declare them, are on every chain of it: `t.offer.gold`.
   */
  function transaction(chain: object, first = chain): object {
    for (const name of ["request", "response"]) {
      Object.defineProperty(chain, name, { value: (...args: unknown[]) => transaction(record(`Transaction.${name}`, args, chain), first) });
    }
    const options = codecs(callOf(first)?.args[0]);
    for (const message of ["offer", "answer"] as const) {
      const entries = Object.fromEntries(Object.keys(codecs(options[message])).map(name =>
        [name, handle({ kind: "message", transaction: first, message, name }, u32Reads)]));
      Object.defineProperty(chain, message, { value: entries, enumerable: false });
    }
    return chain;
  }

  const capturing = (kind: string) => (...args: unknown[]) => {
    const binding = record(kind, args);
    return Object.assign(binding, captures(binding, args[0]));
  };
  const aggregate = (kind: string) => (...args: unknown[]) =>
    record(kind, args, undefined, { atMost: "Aggregate.atMost", atLeast: "Aggregate.atLeast", equals: "Aggregate.equals" });
  const plainCall = (kind: string) => (...args: unknown[]) => record(kind, args);
  const declaration = (kind: string) => (...args: unknown[]) =>
    record(kind, args, undefined, {}, plain(args[0]) ? { ...args[0] } : {});

  /** `literal.number(n)` is `n`, which the build fixes: a bad one is reported where it was given. */
  function literalNumber(...args: unknown[]): unknown {
    const [n] = args;
    if (args.length !== 1 || typeof n !== "number" || !Number.isInteger(n) || n < 0 || n > 0xffff_ffff) {
      trace.problems.push({ site: here(), arg: args.length === 1 ? 0 : -1, message: "literal.number takes a whole number from 0 through 4294967295." });
    }
    return n;
  }

  const api: Record<string, unknown> = {
    deviceClass: (...args: unknown[]) => new DeviceClass("DeviceClass", args),
    // The game itself is a class, the root's (device-class.ts).
    defineGame: (...args: unknown[]) => new DeviceClass("defineGame", args),
    definePackage: declaration("definePackage"),
    // A setup file's (setup-file.ts): its values and link calls, read after the game is built.
    createSetup: (...args: unknown[]) => {
      const setup = record("createSetup", args, undefined, { setParams: "Setup.setParams" }, {}, true);
      return Object.defineProperty(setup, "materialize", {
        value: (...more: unknown[]) => record("Setup.materialize", more, setup, materializedMethods), enumerable: false,
      });
    },
    run: plainCall("run"), sequence: plainCall("sequence"), guards: (...args: unknown[]) => arms(record("guards", args)),
    match: (...args: unknown[]) => arms(record("match", args), typeof args[0] === "object" && args[0] ? oneOfNames.get(args[0]) : undefined),
    all: plainCall("all"), elapsed: plainCall("elapsed"),
    gameTime: plainCall("gameTime"), after: plainCall("after"), sinceStart: plainCall("sinceStart"),
    seconds: duration("seconds", 1000), minutes: duration("minutes", 60_000),
    // Arithmetic (docs/rules.md#arithmetic): a number computed from others, wherever a rule takes a number.
    plus: plainCall("plus"), minus: plainCall("minus"), times: plainCall("times"), div: plainCall("div"), mod: plainCall("mod"),
    least: plainCall("least"), most: plainCall("most"), clamp: plainCall("clamp"),
    absent: plainCall("absent"), transaction: (...args: unknown[]) => transaction(record("transaction", args)),
    self: { id: handle({ kind: "self" }) },
    invariant: plainCall("invariant"), total: aggregate("total"), highest: aggregate("highest"), lowest: aggregate("lowest"),
    count: aggregate("count"), exactlyOne: plainCall("exactlyOne"), conserved: plainCall("conserved"),
    random: { ...codec("random", ["u32", "list"]), capture: capturing("random.capture") },
    event: codec("event", ["u32", "device", "list", "key", "flag"]),
    setup: {
      number: plainCall("setup.number"), Flag: plainCall("setup.Flag"), fromIdentifier: plainCall("setup.fromIdentifier"),
      names, key: plainCall("setup.key"),
      graph: (...args: unknown[]) => record("setup.graph", args, undefined, { neighbours: "SetupGraph.neighbours" }),
      random: codec("setup.random", ["u32"]),
    },
    literal: { number: literalNumber },
    runtime: codec("runtime", ["number", "Flag"]),
    ...codec("state", stateTypes),
    physical: codec("physical", ["number", "Flag"]),
    // A device adapter's own calls: an adapter file a project lists among its roots runs without effect, as the
    // adapter is bundled on its own (adapter-core.ts).
    defineAdapter: () => undefined, definePoll: () => undefined,
    observe: {
      global: (...args: unknown[]) => record("observe.global", args, undefined, u32Reads),
    },
  };
  return {
    api, trace,
    runCallbacks() {
      for (const item of callbacks) {
        running = item.call;
        item.call.returned = item.run();
      }
      running = undefined;
    },
    running: () => running,
    close: () => { closed = true; },
    decide, decided,
  };
}
