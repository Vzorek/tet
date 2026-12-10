// The authoring API's implementation (games/authoring.d.ts declares its types): the build runs a game's definition
// against it, and it records what the definition built. Each function and method returns a record of its call, its
// kind, arguments and receiver, and where it was called; registrations are also kept in order in the trace. Nothing
// is checked here but what only a call can tell (a timer's unit): the class reader (device-class.ts) judges the records.
// See tet/docs/game-build.md#running-the-definition. Uses no Node API: Studio's worker runs it too.

/** The key of a record's call on every value the API returns. */
const callKey = Symbol("tet.call");
/** The key of a reference's description: a field, a capture, the device's own id or a transaction's other side. */
const refKey = Symbol("tet.ref");

/** One call of the API: `kind` names its method as `Interface.method` (or its function), as authoring.d.ts declares it. */
export interface Call {
  readonly kind: string;
  readonly args: readonly unknown[];
  /** The value whose method was called: a field handle, a class, a transaction, a binding. */
  readonly owner?: unknown;
  /** Where it was called: the stack when it was made, mapped to the game's source by definition.ts. */
  readonly site: Error;
  /** What an `onEnter` or `onLeave` callback returned when the build called it, or the `run(...)` given instead: the encounter's action. */
  returned?: unknown;
}

/**
 * What a handle stands for. A neighbor binding's `id` is its capture named "id"; `data` captures are a transaction's or a
 * timeline event's. A field's `cls` is its class, or the `defineGameInfo` value for a game-wide one; `classId` is a
 * class's `id` (`self.id`, or the neighbor's in an encounter meeting that class, by the class's own name); `any` is the
 * catch-all of `guards` and `match`.
 */
export type Ref =
  | { readonly kind: "field"; readonly cls: object; readonly section: "info" | "state" | "physical"; readonly name: string }
  | { readonly kind: "classId"; readonly cls: object }
  | { readonly kind: "any" }
  | { readonly kind: "capture"; readonly binding: object; readonly name: string; readonly data?: boolean }
  | { readonly kind: "neighborValue"; readonly binding: object; readonly name: string }
  | { readonly kind: "self" }
  | { readonly kind: "counterpart"; readonly tx: object };

/** A check the API makes as it is called, which the reader reports at `site` (argument `arg`). */
export interface Problem { readonly site: Error; readonly arg: number; readonly message: string }

/** What one run of a definition made, in call order. */
export interface Trace {
  /** Every call. */
  readonly calls: Call[];
  /** Declarations that return nothing or are kept by name: registrations, reactions, transactions and their members. */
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
const threshold: Methods = { atLeast: "LvarThreshold.atLeast" };
const elementMethods: Methods = {
  atLeast: "ReadableU32Field.atLeast", atMost: "ReadableU32Field.atMost", is: "ElementValue.is", isNot: "ElementValue.isNot",
  inBits: "ElementValue.inBits", notInBits: "ElementValue.notInBits",
};
const observed: Methods = { atLeast: "ObservedValue.atLeast" };
const stale: Methods = { atLeast: "ObservedValue.atLeast", heardWithin: "Stale.heardWithin" };
/** A class met at a range (`charger.near`), narrowed by `where`. */
const reachMethods: Methods = { where: "Reach.where" };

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
const declarations = new Set(["DeviceClass", "defineGame", "defineGameInfo", "definePackage"]);

export interface Authoring {
  api: Record<string, unknown>;
  trace: Trace;
  /** Calls each encounter's callback, once the definition has run. */
  runCallbacks(): void;
  /** The encounter whose callback is running, or threw. */
  running(): Call | undefined;
  /** Ends the run: the definition runs synchronously, and what it calls after it returned goes to `trace.late`. */
  close(): void;
}

/** A new authoring API and the trace it records into. */
export function createAuthoring(): Authoring {
  const trace: Trace = { calls: [], statements: [], classes: [], problems: [], late: [] };
  let closed = false;
  let running: Call | undefined;
  const callbacks: { call: Call; run(): unknown }[] = [];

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
      const name = kind === "DeviceClass" ? "new DeviceClass" : kind.split(".").pop()!;
      trace.problems.push({ site: call.site, arg: -1, message: `${name} declares a part of the game, and an encounter's callback ` +
        "only returns the encounter's action: call it outside the callback." });
      return target;
    }
    trace.calls.push(call);
    if (statement) trace.statements.push(call);
    return target;
  }

  function withMethods<T extends object>(target: T, methods: Methods): T {
    for (const [name, kind] of Object.entries(methods)) {
      Object.defineProperty(target, name, { value: (...args: unknown[]) => record(kind, args, target), enumerable: false });
    }
    return target;
  }

  function handle(ref: Ref, methods: Methods = {}, extra: Record<string, unknown> = {}): object {
    const target = Object.defineProperty({ ...extra }, refKey, { value: ref });
    return withMethods(target, methods);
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
   * A state, info or physical field's handle, with the methods its codec gives it. Under them it has a number field's
   * methods, which its type may lack: a definition that casts a handle to another field type calls them, and the
   * analyzer refuses what they record, as it refuses that call's kind on the field.
   */
  function field(cls: object, section: "info" | "state" | "physical", name: string, codec: unknown): object {
    const ref: Ref = { kind: "field", cls, section, name };
    const [scope, factory] = (kindOf(codec) ?? "").split(".");
    // A neighborhood field of the class an encounter meets is the neighbor's, heard at a time (device-class.ts).
    const heard: Methods = section === "state" && scope === "neighborhood" ? { heardWithin: "Stale.heardWithin" } : {};
    const own = (item: Ref, methods: Methods) => handle(item, { ...u32Reads, ...u32Writes, ...heard, ...methods });
    if (section !== "state") return own(ref, section === "info" && kindOf(codec)?.endsWith(".Flag") ? {} : u32Reads);
    const environment = scope === "environment";
    switch (factory) {
      case "device": return own(ref, deviceMethods);
      case "Flag": return own(ref, { raise: "FlagField.raise", ...environment ? threshold : {} });
      case "GCounter": return own(ref, { add: "GCounterField.add", ...environment ? threshold : {} });
      case "Max": return own(ref, { max: "MaxField.max", ...threshold });
      case "KeyedCounter": {
        const target = own(ref, { add: "KeyedCounterField.add" });
        return Object.defineProperty(target, "at", { value: (...args: unknown[]) =>
          record("KeyedCounterField.at", args, target, threshold) });
      }
      case "ring": case "stack": case "array": {
        const device = kindOf(callOf(codec)!.args[1]) === "local.device";
        const target = own(ref, factory === "array" ? { set: "ArrayField.set" }
          : { append: "ListField.append", pop: "ListField.pop", clear: "ListField.clear" });
        return Object.defineProperties(target, {
          size: { value: (...args: unknown[]) => record("ContainerField.size", args, target, u32Reads) },
          at: { value: (...args: unknown[]) => element("ContainerField.at", args, target, device) },
          last: { value: (...args: unknown[]) => element("ContainerField.last", args, target, device) },
          has: { value: (...args: unknown[]) => record("ContainerField.has", args, target) },
        });
      }
      default: return own(ref, { ...u32Reads, ...u32Writes });
    }
  }

  /** The codecs of an `object(...)` record, or none. */
  const codecs = (value: unknown): Record<string, unknown> => {
    const call = callOf(value);
    return call?.kind === "object" && plain(call.args[0]) ? call.args[0] : {};
  };

  /** One capture of a binding: a recorded read can be tested, a list indexed; `data` captures are a declaration's. */
  function capture(binding: object, name: string, spec: unknown, data = false): object {
    const ref: Ref = { kind: "capture", binding, name, ...data ? { data } : {} };
    const kind = kindOf(spec) ?? "";
    if (kind === "observe.environment") return handle(ref, observed);
    if (kind.startsWith("observe.")) return handle(ref, stale);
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

  const codec = (scope: string, names: readonly string[]) =>
    Object.fromEntries(names.map(name => [name, (...args: unknown[]) => record(`${scope}.${name}`, args)]));
  const scoped = ["number", "Flag", "GCounter", "device"];

  class DeviceClass {
    readonly info: Record<string, object> = {};
    readonly state: Record<string, object> = {};
    readonly physical: Record<string, object> = {};

    constructor(...args: unknown[]) {
      record("DeviceClass", args, undefined, {}, this);
      if (!closed && !running) trace.classes.push(this);
      const schema = args[1];
      const sections = callOf(schema)?.kind === "object" ? { state: schema } : plain(schema) ? schema : {};
      for (const section of ["info", "state", "physical"] as const) {
        for (const [name, item] of Object.entries(codecs(sections[section]))) {
          this[section][name] = field(this, section, name, item);
        }
      }
    }

    /** This device's id: `self.id` in an encounter's callback, or the neighbor's when the encounter meets this class. */
    get id(): object { return handle({ kind: "classId", cls: this }); }
    get touch(): object { return record("Reach", ["touch"], this, reachMethods); }
    get near(): object { return record("Reach", ["near"], this, reachMethods); }
    get far(): object { return record("Reach", ["far"], this, reachMethods); }

    registerEvent(...args: unknown[]): void { record("DeviceClass.registerEvent", args, this, {}, {}, true); }
    onEnter(...args: unknown[]): void { encounter("DeviceClass.onEnter", args, this); }
    onLeave(...args: unknown[]): void { encounter("DeviceClass.onLeave", args, this); }
    tick(...args: unknown[]): void { record("DeviceClass.tick", args, this, {}, {}, true); }
    on(...args: unknown[]): void { record("DeviceClass.on", args, this, {}, {}, true); }
    provisions(...args: unknown[]): void { record("DeviceClass.provisions", args, this, {}, {}, true); }
    invariant(...args: unknown[]): void { record("DeviceClass.invariant", args, this, {}, {}, true); }
    schedule(...args: unknown[]): object { return record("DeviceClass.schedule", args, this); }
    cancel(...args: unknown[]): object { return record("DeviceClass.cancel", args, this); }

    timelineEvent(...args: unknown[]): object {
      const note = record("DeviceClass.timelineEvent", args, this, {}, {} as Record<string, unknown>, true);
      note.data = captures(note, args[1], true);
      return withMethods(note, { push: "TimelineEvent.push" });
    }

    request(...args: unknown[]): object {
      return record("DeviceClass.request", args, this, { send: "Request.send" }, {}, true);
    }
  }

  /**
   * `cls.onEnter(other, (self, other) => action)`: recorded, and its callback called once, when the definition has run
   * (`runCallbacks`), its return kept as the encounter's action (tet/docs/neighborhood-interactions.md#encounters); a
   * `run(...)` in its place is the action already.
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
    if (callOf(callback)?.kind === "run") call.returned = callback;
    if (typeof callback === "function") callbacks.push({ call, run: () => callback(owner, binding) });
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

  function neighbor(...args: unknown[]): object {
    const binding = record("neighbor", args, undefined, {}, {} as Record<string, unknown>);
    bindNeighbor(binding);
    return binding;
  }

  function transaction(...args: unknown[]): object {
    const tx = record("transaction", args, undefined, { start: "Transaction.start" }, {} as Record<string, unknown>, true);
    tx.data = captures(tx, plain(args[1]) ? args[1].data : undefined, true);
    tx.counterpart = handle({ kind: "counterpart", tx });
    for (const name of ["move", "moveUpTo", "respond", "onSettled", "onFailed"]) {
      Object.defineProperty(tx, name, { value: (...members: unknown[]) => {
        record(`Transaction.${name}`, members, tx, {}, {}, true);
      } });
    }
    return tx;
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

  /** `defineGameInfo(object({...}))`: `info` holds a handle per game-wide value, a field of this value (device-class.ts). */
  function defineGameInfo(...args: unknown[]): object {
    const game = record("defineGameInfo", args, undefined, {}, {} as Record<string, unknown>);
    const info: Record<string, object> = {};
    for (const [name, item] of Object.entries(codecs(args[0]))) info[name] = field(game, "info", name, item);
    game.info = info;
    return game;
  }

  const api: Record<string, unknown> = {
    DeviceClass,
    defineGame: declaration("defineGame"),
    defineGameInfo,
    definePackage: declaration("definePackage"),
    object: (...args: unknown[]) => record("object", args, undefined, {}, { properties: args[0] }),
    run: plainCall("run"), sequence: plainCall("sequence"), guards: plainCall("guards"), match: plainCall("match"), any: handle({ kind: "any" }),
    all: plainCall("all"), elapsed: plainCall("elapsed"), due: plainCall("due"),
    seconds: duration("seconds", 1000), minutes: duration("minutes", 60_000),
    neighbor, present: plainCall("present"), absent: plainCall("absent"), transaction,
    self: { id: handle({ kind: "self" }) },
    invariant: plainCall("invariant"), total: aggregate("total"), highest: aggregate("highest"), lowest: aggregate("lowest"),
    count: aggregate("count"), exactlyOne: plainCall("exactlyOne"), conserved: plainCall("conserved"),
    random: { ...codec("random", ["u32", "list"]), capture: capturing("random.capture") },
    event: { ...codec("event", ["u32", "device", "list"]), capture: capturing("event.capture") },
    setup: {
      fromBundle: plainCall("setup.fromBundle"), fromIdentifier: plainCall("setup.fromIdentifier"),
      random: codec("setup.random", ["u32"]),
    },
    local: codec("local", [...scoped, "ring", "stack", "array"]),
    neighborhood: codec("neighborhood", scoped),
    global: codec("global", scoped),
    environment: codec("environment", ["Flag", "GCounter", "Max", "KeyedCounter"]),
    physical: codec("physical", ["number", "Flag"]),
    // A device adapter's own calls: an adapter file a project lists among its roots runs without effect, as the
    // adapter is bundled on its own (adapter-core.ts).
    defineAdapter: () => undefined, definePoll: () => undefined,
    observe: {
      environment: plainCall("observe.environment"), global: plainCall("observe.global"),
      neighborhood: codec("observe.neighborhood", ["max", "sum"]),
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
  };
}
