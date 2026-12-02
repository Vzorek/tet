import { dirname, resolve } from "node:path";
import ts from "typescript";
import { expressions } from "./expressions.js";
import {
  InvalidDefinition, type Action, type AdapterDeclaration, type Capture, type EnvironmentInitializer, type FieldScope,
  type Initializer, type NativeGame, type PackageMetadata, type SetupKey,
} from "./native-model.js";
import { stableSetupKey, type SetupKeyHash } from "./setup-keys.js";

const maxEntries = 32;
const maxElements = 64;
// In a 192-byte frame, 8 bytes of Disnet framing, 9 bytes of link envelope
// and 48 bytes of fixed worst-case codec overhead leave 25 u32 words, including the opcode.
const maxInputWords = 24;
const maxU32 = 0xffff_ffff;
/** Shortest schedule delay: a self-scheduling event submits at most one event per second of game time. */
export const minScheduleDelay = 1000;
// Package v4 stores key names, labels and hardware identifiers as str8.
const maxShortString = 255;

export interface DeviceClassOptions {
  /** Replaces FNV-1a for setup keys; only tests use this, to force collisions. */
  setupKeyHash?: SetupKeyHash;
}

/** Warning: a mini package declares a merge action that differs from its event action and so never runs. */
export const mergeNeverRunsCode = 1006;

export function readDeviceClasses(
  program: ts.Program, authoringFiles: readonly string[], diagnostics: ts.Diagnostic[],
  readOptions: DeviceClassOptions = {},
): NativeGame[] | undefined {
  const checker = program.getTypeChecker();
  const sources = program.getSourceFiles().filter(source =>
    !source.isDeclarationFile && !program.isSourceFileFromExternalLibrary(source));
  const expr = expressions(checker, sources, { rejectDuplicateProperties: true });
  const framework = new Set(authoringFiles.map(file => resolve(file)));
  const factories = new Map<ts.Symbol, string>();
  const namespaces = new Map<ts.Symbol, string>();

  function unalias(symbol: ts.Symbol): ts.Symbol {
    return symbol.flags & ts.SymbolFlags.Alias ? checker.getAliasedSymbol(symbol) : symbol;
  }

  for (const candidate of framework) {
    const file = program.getSourceFile(candidate);
    const module = file && checker.getSymbolAtLocation(file);
    if (!module) continue;
    for (const symbol of checker.getExportsOfModule(module)) {
      if (["DeviceClass", "sequence", "object", "all", "definePackage", "elapsed", "due", "seconds", "minutes"].includes(symbol.name)) {
        factories.set(unalias(symbol), symbol.name);
      }
      if (["event", "random", "setup", "local", "neighborhood", "global", "environment"].includes(symbol.name)) namespaces.set(unalias(symbol), symbol.name);
    }
  }

  function referenceSymbol(node: ts.Expression): ts.Symbol | undefined {
    if (ts.isIdentifier(node)) return expr.symbol(node);
    if (!ts.isPropertyAccessExpression(node) || node.questionDotToken) return;
    const owner = referenceSymbol(expr.resolve(node.expression));
    if (!owner || !(owner.flags & ts.SymbolFlags.Module)) return;
    const member = checker.getExportsOfModule(owner).find(item => item.name === node.name.text);
    return member && unalias(member);
  }

  function isDeviceConstructor(node: ts.Expression): node is ts.NewExpression {
    if (!ts.isNewExpression(node)) return false;
    const symbol = referenceSymbol(expr.resolve(node.expression));
    return !!symbol && factories.get(symbol) === "DeviceClass";
  }

  function namespaceMember(callee: ts.Expression): string | undefined {
    if (!ts.isPropertyAccessExpression(callee) || callee.questionDotToken) return;
    const owner = expr.resolve(callee.expression);
    const ownerSymbol = referenceSymbol(owner);
    const namespace = ownerSymbol && (namespaces.get(ownerSymbol) ?? namespaceMember(owner));
    if (!namespace || !ownerSymbol) return;
    const member = checker.getExportsOfModule(ownerSymbol).find(item => item.name === callee.name.text);
    if (member && referenceSymbol(callee) === unalias(member)) return `${namespace}.${callee.name.text}`;
  }

  function callKind(call: ts.CallExpression): string | undefined {
    if (call.questionDotToken) return;
    const callee = expr.resolve(call.expression);
    const symbol = referenceSymbol(callee);
    const factory = symbol && factories.get(symbol);
    if (factory && factory !== "DeviceClass") return factory;
    const member = namespaceMember(callee);
    if (member) return member;
    const direct = expr.unwrap(call.expression);
    if (!ts.isPropertyAccessExpression(direct) || direct.questionDotToken) return;
    const declaration = checker.getResolvedSignature(call)?.declaration;
    if (!declaration || (!ts.isMethodSignature(declaration) && !ts.isMethodDeclaration(declaration)) ||
        !framework.has(resolve(declaration.getSourceFile().fileName))) return;
    const owner = declaration.parent;
    if ((ts.isInterfaceDeclaration(owner) || ts.isClassDeclaration(owner)) && owner.name &&
        ts.isIdentifier(declaration.name) && direct.name.text === declaration.name.text) {
      return `${owner.name.text}.${declaration.name.text}`;
    }
  }

  const rootFiles = new Set(program.getRootFileNames().map(file => resolve(file)));
  const defaults = sources.filter(source => rootFiles.has(resolve(source.fileName)))
    .flatMap(source => source.statements.filter(ts.isExportAssignment)).filter(statement => !statement.isExportEquals);
  function packageCall(statement: ts.ExportAssignment, respectWrites = true): ts.CallExpression | undefined {
    const node = expr.resolve(statement.expression, respectWrites);
    return ts.isCallExpression(node) && callKind(node) === "definePackage" ? node : undefined;
  }
  function exportedClasses(statement: ts.ExportAssignment, respectWrites = true): ts.Expression[] {
    const wrapper = packageCall(statement, respectWrites);
    const input = wrapper ? wrapper.arguments[0] && expr.properties(wrapper.arguments[0])?.get("classes") : statement.expression;
    if (!input) throw new InvalidDefinition(wrapper ?? statement, "A package requires a static classes array.");
    const exported = expr.resolve(input, respectWrites);
    if (wrapper && !ts.isArrayLiteralExpression(exported))
      throw new InvalidDefinition(input, "A package requires a static classes array.");
    return ts.isArrayLiteralExpression(exported)
      ? exported.elements.map(element => expr.resolve(element, respectWrites))
      : [exported];
  }

  const definitions = defaults.filter(statement => packageCall(statement, false) || exportedClasses(statement, false).some(isDeviceConstructor));
  if (!definitions.length) return;
  if (definitions.length !== 1) {
    throw new InvalidDefinition(definitions[1], "A native package must have one default export of its device classes.");
  }
  const wrapper = packageCall(definitions[0]);
  let requiredRoot: "mini" | "full" = "mini";
  let allowPause: boolean | undefined;
  let pausedEvents: "discard" | undefined;
  let adaptersNode: ts.Expression | undefined;
  if (wrapper) {
    if (wrapper.arguments.length !== 1) throw new InvalidDefinition(wrapper, "definePackage requires one static object.");
    const options = properties(wrapper.arguments[0], ["root", "allowPause", "pausedEvents", "classes", "adapters"], "package");
    const root = options.get("root");
    const value = root ? expr.literal(root) : "mini";
    if (value !== "mini" && value !== "full") throw new InvalidDefinition(root ?? wrapper, "Package root must be mini or full.");
    requiredRoot = value;
    const pausable = options.get("allowPause");
    const allowed = pausable && expr.literal(pausable);
    if (pausable && typeof allowed !== "boolean") throw new InvalidDefinition(pausable, "Package allowPause must be true or false.");
    allowPause = allowed as boolean | undefined;
    const paused = options.get("pausedEvents");
    const policy = paused && expr.literal(paused);
    if (paused && policy !== "discard") throw new InvalidDefinition(paused, "Package pausedEvents must be discard.");
    pausedEvents = policy as "discard" | undefined;
    adaptersNode = options.get("adapters");
  }
  const declarations = exportedClasses(definitions[0]);
  if (!declarations.length) throw new InvalidDefinition(definitions[0], "A package requires at least one device class.");
  const constructors = declarations.filter(isDeviceConstructor);
  if (declarations.length !== constructors.length || new Set(constructors).size !== constructors.length) {
    throw new InvalidDefinition(definitions[0], "Export distinct static, immutable device class declarations.");
  }

  function fail(node: ts.Node | undefined, message: string): never {
    throw new InvalidDefinition(node ?? definitions[0], message);
  }

  function nameOf(node: ts.Expression | undefined, label: string): string {
    return identifier(node, node && expr.literal(node), label);
  }

  function identifier(node: ts.Node | undefined, name: unknown, label: string): string {
    if (typeof name !== "string" || !/^[a-zA-Z][a-zA-Z0-9_]*$/.test(name) || name.includes("__")) {
      fail(node, `The ${label} must be a literal identifier with letters, digits, or single underscores.`);
    }
    return name;
  }

  function u32(node: ts.Expression | undefined, label: string, min = 0, max = maxU32): number {
    const value = node && expr.literal(node);
    if (typeof value !== "number" || !Number.isInteger(value) || value < min || value > max) {
      fail(node, `The ${label} must be a literal integer from ${min} through ${max}.`);
    }
    return value;
  }

  // A timer duration: a literal number of ms, or seconds(n) or minutes(n) of a literal.
  function milliseconds(input: ts.Expression | undefined): number {
    const node = input && expr.resolve(input);
    const kind = node && ts.isCallExpression(node) ? callKind(node) : undefined;
    if (!node || !ts.isCallExpression(node) || (kind !== "seconds" && kind !== "minutes")) {
      return u32(input, "timer duration in milliseconds");
    }
    const unit = kind === "seconds" ? 1000 : 60_000;
    return unit * u32(node.arguments[0], `timer duration in ${kind}`, 0, Math.floor(maxU32 / unit));
  }

  function memberOwner(call: ts.CallExpression): ts.Expression {
    const callee = expr.unwrap(call.expression);
    if (!ts.isPropertyAccessExpression(callee)) fail(call, "Expected a direct framework method call.");
    return expr.resolve(callee.expression);
  }

  const arities = new Map([
    ["object", 1], ["definePackage", 1], ["setup.random.u32", 2], ["elapsed", 1], ["due", 0], ["seconds", 1], ["minutes", 1],
    ["DeviceClass.schedule", 2], ["DeviceClass.cancel", 1],
    ["random.u32", 2], ["random.list", 2], ["random.capture", 1], ["CapturedList.at", 1],
    ["event.u32", 2], ["event.list", 2], ["event.capture", 1],
    ["ReadableU32Field.atLeast", 1], ["U32Field.add", 1], ["U32Field.subtract", 1], ["U32Field.set", 1],
    ["U32Field.subtractClamped", 1], ["FlagField.raise", 0], ["GCounterField.add", 1],
  ]);
  const scopes = new Set(["local", "neighborhood", "global", "environment"]);
  const eventsByClass = new Map(constructors.map(definition => [definition, new Map<string, ts.CallExpression>()]));

  function register(call: ts.CallExpression): void {
    const owner = memberOwner(call);
    const events = isDeviceConstructor(owner) && eventsByClass.get(owner);
    if (!events) fail(call, "Register events on an exported device class.");
    if (!ts.isExpressionStatement(call.parent) || !ts.isSourceFile(call.parent.parent)) {
      fail(call, "Register events in top-level expression statements.");
    }
    const name = nameOf(call.arguments[0], "event name");
    if (events.has(name)) fail(call, `Duplicate event "${name}".`);
    events.set(name, call);
    if (events.size > maxEntries) fail(call, `At most ${maxEntries} events are supported.`);
  }

  function staticExpression(input: ts.Expression): void {
    const node = expr.unwrap(input);
    if (ts.isCallExpression(node)) {
      const kind = callKind(node);
      if (!kind) fail(node, "Native device classes support only static framework calls.");
      const arity = arities.get(kind);
      if (arity !== undefined && node.arguments.length !== arity) {
        fail(node, `${kind} requires ${arity} arguments.`);
      }
      if (kind !== "sequence" && kind !== "all" && node.arguments.some(ts.isSpreadElement)) {
        fail(node, "Only sequences and predicate conjunctions support spread arguments.");
      }
      if (kind === "DeviceClass.registerEvent") register(node);
      staticExpression(node.expression);
      for (const argument of node.arguments) staticExpression(argument);
      return;
    }
    if (ts.isNewExpression(node)) {
      if (!isDeviceConstructor(node) || !eventsByClass.has(node)) {
        fail(node, "Export each static DeviceClass constructor from the native package.");
      }
      if (!node.arguments || node.arguments.length < 2 || node.arguments.length > 3 ||
          node.arguments.some(ts.isSpreadElement)) {
        fail(node, "A device class requires a name, a schema, and optional options.");
      }
      staticExpression(node.expression);
      for (const argument of node.arguments ?? []) staticExpression(argument);
      return;
    }
    if (ts.isPropertyAccessExpression(node) && !node.questionDotToken) {
      staticExpression(node.expression);
      return;
    }
    if (ts.isArrayLiteralExpression(node)) {
      for (const element of node.elements) staticExpression(element);
      return;
    }
    if (ts.isObjectLiteralExpression(node)) {
      for (const property of node.properties) {
        if (ts.isPropertyAssignment(property) && !ts.isComputedPropertyName(property.name)) {
          staticExpression(property.initializer);
        } else if (ts.isSpreadAssignment(property)) {
          staticExpression(property.expression);
        } else if (!ts.isShorthandPropertyAssignment(property) || property.objectAssignmentInitializer) {
          fail(property, "Native objects require static property assignments.");
        }
      }
      return;
    }
    if (ts.isSpreadElement(node)) {
      staticExpression(node.expression);
      return;
    }
    if (ts.isIdentifier(node) || ts.isLiteralExpression(node) || node.kind === ts.SyntaxKind.TrueKeyword ||
        node.kind === ts.SyntaxKind.FalseKeyword || node.kind === ts.SyntaxKind.NullKeyword ||
        (ts.isPrefixUnaryExpression(node) && node.operator === ts.SyntaxKind.MinusToken &&
         ts.isNumericLiteral(node.operand))) return;
    fail(node, "Native device classes support only static expressions.");
  }

  for (const source of sources) {
    if (framework.has(resolve(source.fileName))) continue;
    for (const statement of source.statements) {
      if (ts.isImportDeclaration(statement) || ts.isExportDeclaration(statement) ||
          ts.isInterfaceDeclaration(statement) || ts.isTypeAliasDeclaration(statement) ||
          ts.isEmptyStatement(statement)) continue;
      if (ts.isVariableStatement(statement) && (statement.declarationList.flags & ts.NodeFlags.Const)) {
        for (const declaration of statement.declarationList.declarations) {
          if (!ts.isIdentifier(declaration.name) || !declaration.initializer) {
            fail(declaration, "Native declarations require a const identifier with a static initializer.");
          }
          staticExpression(declaration.initializer);
        }
      } else if (ts.isExportAssignment(statement) && statement === definitions[0]) {
        staticExpression(statement.expression);
      } else if (ts.isExpressionStatement(statement) && ts.isCallExpression(statement.expression) &&
                 callKind(statement.expression) === "DeviceClass.registerEvent") {
        staticExpression(statement.expression);
      } else {
        fail(statement, "Native device classes require top-level const declarations and event registrations.");
      }
    }
  }

  function frameworkCall(input: ts.Expression | undefined, kind: string, message: string): ts.CallExpression {
    const node = input && expr.resolve(input);
    if (!node || !ts.isCallExpression(node) || callKind(node) !== kind) fail(input, message);
    return node;
  }

  // `{ hosts: ["box"], stateOnly: ["peek"] }`: names are resolved once every class is known.
  function proxiedOptions(node: ts.Expression) {
    const options = properties(node, ["hosts", "stateOnly"], "proxied class options");
    const names = (key: string, required: boolean) => {
      const input = options.get(key);
      if (!input) {
        if (required) fail(node, `A proxied class requires ${key}.`);
        return { values: [] as string[], nodes: [] as ts.Expression[] };
      }
      const list = expr.resolve(input);
      if (!ts.isArrayLiteralExpression(list)) fail(input, `Declare proxied ${key} as a static array of names.`);
      const values = list.elements.map(element => nameOf(element, `proxied ${key} entry`));
      if (new Set(values).size !== values.length) fail(input, `Proxied ${key} lists a name twice.`);
      if (required && !values.length) fail(input, `A proxied class requires at least one host class.`);
      return { values, nodes: [...list.elements] };
    };
    const hosts = names("hosts", true);
    const stateOnly = names("stateOnly", false);
    return { node, hosts: hosts.values, hostNodes: hosts.nodes, stateOnly: stateOnly.values, stateOnlyNodes: stateOnly.nodes };
  }

  function properties(
    input: ts.Expression | undefined, keys: readonly string[], label: string,
  ): Map<string, ts.Expression> {
    const entries = input && expr.properties(input);
    if (!entries) fail(input, `Declare ${label} with a static object with distinct keys.`);
    for (const [name, value] of entries) {
      if (!keys.includes(name)) fail(value, `Unsupported ${label} property "${name}".`);
    }
    return entries;
  }

  type BundleUse = {
    node: ts.CallExpression; kind: SetupKey["kind"]; min: number; max: number; labels?: SetupKey["labels"];
  };
  const bundle = new Map<string, { descriptor: Extract<Initializer, { kind: "bundle" }>; uses: BundleUse[] }>();

  function shortString(node: ts.Node | undefined, value: string, label: string): void {
    if (value.length === 0 || Buffer.byteLength(value, "utf8") > maxShortString) {
      fail(node, `The ${label} must be 1 through ${maxShortString} UTF-8 bytes.`);
    }
  }

  // Optional `{ values: { label: value } }` names allowed values for setup tools.
  function bundleLabels(
    input: ts.Expression | undefined, kind: SetupKey["kind"], min: number, max: number,
  ): SetupKey["labels"] | undefined {
    if (!input) return;
    const values = properties(input, ["values"], "setup bundle options").get("values");
    const entries = values && expr.properties(values);
    if (!entries || entries.size === 0 || entries.size > 255) {
      fail(values ?? input, "Setup labels require a static object with 1 through 255 distinct names.");
    }
    const labels = [...entries].map(([label, node]) => {
      shortString(node, label, "setup label");
      const literal = expr.literal(node);
      const value = kind === "flag" && typeof literal === "boolean" ? Number(literal) : literal;
      if (typeof value !== "number" || !Number.isInteger(value) || value < min || value > max) {
        fail(node, `Setup label "${label}" must be a literal value from ${min} through ${max}.`);
      }
      return { label, value };
    });
    if (new Set(labels.map(item => item.value)).size !== labels.length) {
      fail(values, "Setup labels must name distinct values.");
    }
    return labels.sort((a, b) => a.value - b.value || (a.label < b.label ? -1 : 1));
  }

  function initializer(
    input: ts.Expression | undefined, kind: "number" | "flag" | "counter", min: number, max: number,
  ): Initializer {
    const node = input && expr.resolve(input);
    if (node && ts.isCallExpression(node)) {
      switch (callKind(node)) {
        case "setup.fromBundle": {
          if (node.arguments.length < 1 || node.arguments.length > 2) fail(node, "setup.fromBundle requires a key and optional labels.");
          const name = expr.literal(node.arguments[0]);
          if (typeof name !== "string") fail(node, "Use a nonempty literal setup bundle key.");
          shortString(node.arguments[0], name, "setup bundle key");
          const keyKind = kind === "flag" ? "flag" : "number";
          const use = { node, kind: keyKind, min, max, labels: bundleLabels(node.arguments[1], keyKind, min, max) } as const;
          const existing = bundle.get(name);
          if (existing) {
            existing.uses.push(use);
            return existing.descriptor;
          }
          const descriptor = { kind: "bundle" as const, key: 0, name, index: 0 };
          bundle.set(name, { descriptor, uses: [use] });
          return descriptor;
        }
        case "setup.random.u32": {
          if (kind === "flag") fail(node, "A flag initializer must be a boolean or setup bundle value.");
          const low = u32(node.arguments[0], "setup random minimum", min, max);
          const high = u32(node.arguments[1], "setup random maximum", low, max);
          return { kind: "random", min: low, max: high };
        }
      }
    }
    if (kind === "flag") {
      const value = input ? expr.literal(input) : false;
      if (typeof value !== "boolean") fail(input, "A flag initializer must be a literal boolean or setup bundle value.");
      return { kind: "literal", value: Number(value) };
    }
    return { kind: "literal", value: input ? u32(input, "initial field value", min, max) : 0 };
  }

  if (constructors.length > maxEntries) fail(definitions[0], `At most ${maxEntries} device classes are supported.`);
  const classes = constructors.map(definition => {
    const [nameNode, schemaNode, optionsNode] = definition.arguments!;
    const name = nameOf(nameNode, "device-class name");
    const options = optionsNode && properties(optionsNode, ["singleton", "proxied"], "device class options");
    const singletonNode = options && options.get("singleton");
    const singleton = singletonNode ? expr.literal(singletonNode) : false;
    if (typeof singleton !== "boolean") fail(singletonNode, "Use a literal boolean singleton option.");
    const proxiedNode = options && options.get("proxied");
    const proxied = proxiedNode && proxiedOptions(proxiedNode);
    if (proxied && singleton) fail(proxiedNode, "A proxied class runs on cards; it cannot be the singleton.");
    return { definition, name, singleton, schemaNode, proxied };
  }).sort((a, b) => a.name < b.name ? -1 : a.name === b.name ? 0 : 1);
  const names = new Set<string>();
  let singletonClass: ts.NewExpression | undefined;
  for (const { proxied } of classes) {
    for (const [index, host] of (proxied?.hosts ?? []).entries()) {
      const target = classes.find(item => item.name === host);
      if (!target) fail(proxied!.hostNodes[index], `Proxied class host "${host}" is not a device class of this package.`);
      if (target.proxied) fail(proxied!.hostNodes[index], `Proxied class host "${host}" is itself proxied; a host must be a board.`);
    }
  }
  for (const { definition, name, singleton } of classes) {
    if (names.has(name)) fail(definition, `Duplicate device class "${name}".`);
    names.add(name);
    if (singleton) {
      if (singletonClass) fail(definition, "A native package supports only one singleton device class.");
      singletonClass = definition;
    }
  }

  const games = classes.map(({ definition, name, singleton, schemaNode, proxied }, index) => {
    const classInfo = { name, code: index + 1, singleton };
    const game: NativeGame = { classInfo, fields: [], targets: [], predicates: [], operations: [] };
    if (proxied) {
      game.proxied = {
        hosts: proxied.hosts.map(host => classes.findIndex(item => item.name === host)),
        stateOnly: proxied.stateOnly, node: proxied.node,
      };
    }
    const resolved = expr.resolve(schemaNode);
    const legacy = ts.isCallExpression(resolved) && callKind(resolved) === "object";
    if (legacy) game.legacyObject = true;
    const schema = legacy
      ? new Map([["state", schemaNode]])
      : properties(schemaNode, ["info", "state"], "the device schema");
    let fieldCode = 0;
    for (const section of ["info", "state"] as const) {
      const input = schema.get(section);
      if (section === "info" && !input) continue;
      const object = frameworkCall(input, "object", `Declare device ${section} with a static object codec.`);
      const codecs = expr.properties(object.arguments[0]);
      if (!codecs) fail(object, `Device ${section} requires a static object with distinct codec keys.`);
      for (const name of [...codecs.keys()].sort()) {
        const input = codecs.get(name)!;
        identifier(input, name, `${section} field name`);
        const codec = expr.resolve(input);
        if (!ts.isCallExpression(codec)) fail(input, "Declare each field with a supported codec.");
        const [scopeName, factory] = callKind(codec)?.split(".") ?? [];
        if (!scopes.has(scopeName) || !["number", "Flag", "GCounter"].includes(factory)) {
          fail(codec, "Use a scoped number, Flag, or GCounter codec.");
        }
        const scope = scopeName as FieldScope;
        const codecKind = factory === "number" ? "number" : factory === "Flag" ? "flag" : "counter";
        if (scope === "environment" && (!singleton || section === "info" || codecKind === "number")) {
          fail(codec, "Declare environment Flags and GCounters in the singleton device class state.");
        }
        let min = 0;
        let max = codecKind === "flag" ? 1 : maxU32;
        let initial = codec.arguments[0];
        if (codecKind === "number" && codec.arguments.length === 2) {
          const limits = properties(codec.arguments[0], ["min", "max"], "integer codec bounds");
          min = u32(limits.get("min"), "integer codec minimum");
          max = u32(limits.get("max"), "integer codec maximum", min);
          initial = codec.arguments[1];
        } else if (codec.arguments.length > 1) {
          fail(codec, "Provide one initializer, with optional bounds before a number initializer.");
        }
        const init = initializer(initial, codecKind, min, max);
        const metadata = { name, scope, section, initializer: init, ownerClass: classInfo.code, fieldCode: ++fieldCode };
        if (codecKind === "number" || section === "info") {
          game.fields.push({ ...metadata, codecKind, min, max, value: init.kind === "literal" ? init.value : min });
        } else {
          game.targets.push({ ...metadata, kind: codecKind });
        }
        if (game.fields.length > maxEntries || game.targets.length > maxEntries) {
          fail(codec, `At most ${maxEntries} scalar fields and ${maxEntries} monotonic fields are supported per class.`);
        }
      }
    }
    return { definition, game };
  });

  const root = games.find(({ definition }) => definition === singletonClass);
  const environmentTargets = root?.game.targets.filter(target => target.scope === "environment") ?? [];
  const bundleKeys = [...bundle.keys()].sort();
  const keys = setupKeys(bundleKeys);
  const environment = environmentInitializers();
  const metadata: PackageMetadata = {
    keys, environment, adapters: adapterDeclarations(),
    ...(allowPause !== undefined ? { allowPause } : {}), ...(pausedEvents ? { pausedEvents } : {}),
  };

  // A key's allowed values satisfy every field that reads it; values are never clamped.
  function setupKeys(names: readonly string[]): SetupKey[] {
    const owners = new Map<number, string>();
    const result = names.map((name, index): SetupKey => {
      const { descriptor, uses } = bundle.get(name)!;
      const kind = uses[0].kind;
      const conflict = uses.find(use => use.kind !== kind);
      if (conflict) fail(conflict.node, `Setup key "${name}" is used as both a number and a flag.`);
      const min = Math.max(...uses.map(use => use.min));
      const max = Math.min(...uses.map(use => use.max));
      if (min > max) {
        fail(uses[uses.length - 1].node, `Setup key "${name}" has no value allowed by every field using it.`);
      }
      const labelled = uses.filter(use => use.labels);
      const labels = labelled[0]?.labels ?? [];
      const different = labelled.find(use => JSON.stringify(use.labels) !== JSON.stringify(labels));
      if (different) fail(different.node, `Setup key "${name}" declares different labels in different fields.`);
      const outside = labels.find(item => item.value < min || item.value > max);
      if (outside) {
        fail(labelled[0].node, `Setup label "${outside.label}" is outside ${min} through ${max}, the range every field using "${name}" allows.`);
      }
      const key = stableSetupKey(name, readOptions.setupKeyHash);
      const previous = owners.get(key);
      if (previous !== undefined) {
        fail(uses[0].node, `Setup keys "${previous}" and "${name}" both hash to 0x${key.toString(16)}; rename one of them.`);
      }
      owners.set(key, name);
      descriptor.key = key;
      descriptor.index = index + 1;
      return { key, name, kind, min, max, labels };
    });
    return result.sort((a, b) => a.key - b.key);
  }

  // The root resolves these once per session; every device then installs the same values.
  function environmentInitializers(): EnvironmentInitializer[] {
    return environmentTargets.map((target): EnvironmentInitializer => {
      const code = target.ownerClass! * 0x1_0000 + target.fieldCode!;
      const init: Initializer = target.initializer ?? { kind: "literal", value: 0 };
      switch (init.kind) {
        case "literal": return { code, kind: "literal", value: init.value };
        case "random": return { code, kind: "random", min: init.min, max: init.max };
        case "bundle": return { code, kind: "bundle", key: init.key };
      }
    }).sort((a, b) => a.code - b.code);
  }

  function adapterDeclarations(): AdapterDeclaration[] {
    if (!adaptersNode) return [];
    const byClass = expr.properties(adaptersNode);
    if (!byClass) fail(adaptersNode, "Declare adapters as a static object of class names.");
    const result: AdapterDeclaration[] = [];
    for (const [className, input] of byClass) {
      if (!names.has(className)) fail(input, `Adapters name unknown device class "${className}".`);
      const byHardware = expr.properties(input);
      if (!byHardware) fail(input, "Declare a class's adapters as a static object of hardware types.");
      for (const [hardware, pathNode] of byHardware) {
        shortString(pathNode, hardware, "hardware type");
        const path = expr.literal(pathNode);
        if (typeof path !== "string" || !path) fail(pathNode, "An adapter must be a literal relative path.");
        // Paths are relative to the file that spells them, like an import.
        const base = dirname(expr.resolve(pathNode).getSourceFile().fileName);
        result.push({ className, hardware, path: resolve(base, path), node: pathNode });
      }
    }
    return result;
  }

  function lowerEvents(definition: ts.NewExpression, game: NativeGame): void {
    const events = eventsByClass.get(definition)!;
    const fieldCodes = new Map(game.fields.map(({ name, section }, index) => [`${section}.${name}`, index + 1]));
    const targetCodes = new Map(game.targets
      .map(({ name, scope }, index) => [`${scope === "environment" ? "environment" : "state"}.${name}`, index + 1]));

    function fieldReference(input: ts.Expression): { owner: ts.Expression; section: string; name: string } | undefined {
      const field = expr.resolve(input);
      if (!ts.isPropertyAccessExpression(field) || field.questionDotToken) return;
      const section = expr.resolve(field.expression);
      if (!ts.isPropertyAccessExpression(section) || section.questionDotToken ||
          (section.name.text !== "info" && section.name.text !== "state")) return;
      return { owner: expr.resolve(section.expression), section: section.name.text, name: field.name.text };
    }

    function scalarCode(input: ts.Expression): number | undefined {
      const ref = fieldReference(input);
      if (ref?.owner !== definition) return;
      const code = fieldCodes.get(`${ref.section}.${ref.name}`);
      if (code !== undefined && game.fields[code - 1].codecKind !== "flag") return code;
    }

    function targetCode(input: ts.Expression): number | undefined {
      const ref = fieldReference(input);
      if (ref?.section !== "state") return;
      if (ref.owner === root?.definition) {
        const shared = targetCodes.get(`environment.${ref.name}`);
        if (shared !== undefined) return shared;
      }
      if (ref.owner === definition) return targetCodes.get(`state.${ref.name}`);
    }

    function updateCode(call: ts.CallExpression): number {
      const code = scalarCode(memberOwner(call));
      if (code === undefined || game.fields[code - 1].section !== "state") {
        fail(call, "Update a number field in this device class's state.");
      }
      return code;
    }

    function contributionCode(call: ts.CallExpression, kind: "flag" | "counter"): number {
      const owner = memberOwner(call);
      const code = targetCode(owner);
      if (code === undefined || game.targets[code - 1].kind !== kind) {
        const ref = fieldReference(owner);
        if (ref && root && ref.owner === root.definition && definition !== root.definition) {
          fail(call, "Only environment fields accept contributions from outside the singleton device class.");
        }
        fail(call, "Contribute to this device class's state or a singleton environment field.");
      }
      return code;
    }

    type CaptureSlot = { descriptor: Capture; list: boolean };
    type Binding = { call: ts.CallExpression; slots: Map<string, CaptureSlot> };

    function bounds(input: ts.Expression | undefined, namespace: "event" | "random"): Pick<Capture, "min" | "max"> {
      const call = frameworkCall(input, `${namespace}.u32`, `Declare this capture with ${namespace}.u32.`);
      const min = u32(call.arguments[0], `${namespace} lower bound`);
      const max = u32(call.arguments[1], `${namespace} upper bound`, min);
      return { min, max };
    }

    function binding(input: ts.Expression): Binding {
      const call = expr.resolve(input);
      const kind = ts.isCallExpression(call) && callKind(call);
      if (!ts.isCallExpression(call) || (kind !== "random.capture" && kind !== "event.capture")) {
        fail(input, "Register captures with a static random.capture or event.capture binding.");
      }
      const values = call.arguments[0] && expr.properties(call.arguments[0]);
      if (!values || values.size > maxEntries) {
        fail(call, `Captures require a static object with up to ${maxEntries} distinct keys.`);
      }
      let elements = 0;
      let inputWords = 0;
      const slots = new Map<string, CaptureSlot>();
      for (const name of [...values.keys()].sort()) {
        const value = values.get(name)!;
        identifier(value, name, "capture name");
        const spec = expr.resolve(value);
        const specKind = ts.isCallExpression(spec) && callKind(spec);
        const recorded = specKind === "event.u32" || specKind === "event.list";
        if (recorded && kind !== "event.capture") fail(value, "Use event.capture to bind recorded event inputs.");
        const namespace = recorded ? "event" : "random";
        const list = ts.isCallExpression(spec) && specKind === `${namespace}.list`;
        const count = list ? u32(spec.arguments[0], `${namespace} list length`, 1, maxElements) : 1;
        const range = bounds(list ? spec.arguments[1] : value, namespace);
        elements += count;
        if (elements > maxElements) fail(value, `At most ${maxElements} capture elements are supported per event.`);
        const descriptor: Capture = { name, code: slots.size + 1, ...range, count };
        if (recorded) {
          descriptor.payloadWord = inputWords + 1;
          inputWords += count;
          if (inputWords > maxInputWords) {
            fail(value, `At most ${maxInputWords} recorded input words fit in one owner-link operation.`);
          }
        }
        slots.set(name, { list, descriptor });
      }
      return { call, slots };
    }

    function captureSlot(input: ts.Expression, captures: Binding | undefined): CaptureSlot {
      const access = expr.resolve(input);
      if (!ts.isPropertyAccessExpression(access) || expr.resolve(access.expression) !== captures?.call) {
        fail(input, "The operand must use the capture binding registered on this event.");
      }
      const slot = captures.slots.get(access.name.text);
      if (!slot) fail(input, `Unknown capture "${access.name.text}".`);
      return slot;
    }

    function operand(input: ts.Expression, captures: Binding | undefined): Omit<Action, "code" | "kind"> {
      if (expr.literal(input) !== undefined) return { value: u32(input, "update amount") };
      const node = expr.resolve(input);
      if (ts.isCallExpression(node) && callKind(node) === "CapturedList.at") {
        const slot = captureSlot(memberOwner(node), captures);
        if (!slot.list) fail(input, "Only captured lists support indexed operands.");
        const element = u32(node.arguments[0], "capture index", 0, slot.descriptor.count - 1);
        return { value: 0, capture: slot.descriptor.code, element };
      }
      if (ts.isPropertyAccessExpression(node)) {
        const code = scalarCode(node);
        if (code !== undefined) return { value: 0, valueField: code };
        if (fieldReference(node)) fail(input, "Use a numeric scalar field from this device class as the operand.");
        const owner = expr.resolve(node.expression);
        if (node.name.text === "length" && ts.isPropertyAccessExpression(owner)) {
          const slot = captureSlot(owner, captures);
          if (!slot.list) fail(input, "Only captured lists have a length.");
          return { value: slot.descriptor.count };
        }
        const slot = captureSlot(node, captures);
        if (slot.list) fail(input, "Select a captured list element with a literal .at(index) call.");
        return { value: 0, capture: slot.descriptor.code, element: 0 };
      }
      fail(input, "An update amount must be a literal u32, a numeric device field, or a registered capture.");
    }

    function flatten<T>(
      input: ts.Expression, read: (node: ts.CallExpression) => T, limit: number,
    ): T[] {
      const active = new Set<ts.Expression>();
      const memo = new Map<ts.Expression, T[]>();

      function visit(expression: ts.Expression): T[] {
        const node = expr.resolve(expression);
        const cached = memo.get(node);
        if (cached) return cached;
        if (active.has(node)) fail(expression, "A sequence cannot contain itself.");
        active.add(node);
        const result: T[] = [];
        const children = ts.isArrayLiteralExpression(node) ? node.elements :
          ts.isCallExpression(node) && callKind(node) === "sequence" ? node.arguments : undefined;
        if (children) {
          for (const child of children) {
            if (ts.isSpreadElement(child)) {
              const array = expr.resolve(child.expression);
              if (!ts.isArrayLiteralExpression(array)) fail(child, "Action spreads require a static array.");
              result.push(...visit(array));
            } else {
              result.push(...visit(child));
            }
            if (result.length > limit) fail(expression, `This action supports at most ${limit} updates.`);
          }
        } else if (ts.isCallExpression(node)) {
          result.push(read(node));
        } else {
          fail(expression, "An action must be a static field action, action array, or sequence.");
        }
        active.delete(node);
        memo.set(node, result);
        return result;
      }

      return visit(input);
    }

    function readGuards(dependency: ts.Expression): ts.CallExpression[] {
      const guards: ts.CallExpression[] = [];
      const activeGuards = new Set<ts.Expression>();
      const visit = (expression: ts.Expression): void => {
        const node = expr.resolve(expression);
        if (activeGuards.has(node)) fail(expression, "A predicate conjunction cannot contain itself.");
        activeGuards.add(node);
        if (ts.isCallExpression(node) && callKind(node) === "all") {
          if (!node.arguments.length) fail(node, "A predicate conjunction requires at least one dependency.");
          for (const child of node.arguments) {
            if (ts.isSpreadElement(child)) {
              const values = expr.resolve(child.expression);
              if (!ts.isArrayLiteralExpression(values) || !values.elements.length)
                fail(child, "Predicate spreads require a nonempty static array.");
              for (const value of values.elements) {
                if (ts.isSpreadElement(value)) fail(value, "Nested predicate spreads are unsupported.");
                visit(value);
              }
            } else visit(child);
          }
        } else {
          const kind = ts.isCallExpression(node) ? callKind(node) : undefined;
          guards.push(frameworkCall(node, kind === "elapsed" || kind === "due" ? kind : "ReadableU32Field.atLeast",
            "An event dependency must be a field atLeast predicate, elapsed, due, or all conjunction."));
          if (guards.length > maxEntries) fail(expression, `At most ${maxEntries} predicates are supported per event.`);
        }
        activeGuards.delete(node);
      };
      visit(dependency);
      return guards;
    }

    const names = [...events.keys()].sort();
    const dependencies = new Map(names.flatMap(name => {
      const event = events.get(name)!;
      if (event.arguments.length !== 4 && event.arguments.length !== 5) return [];
      const dependency = event.arguments[event.arguments.length === 5 ? 2 : 1];
      return [[name, { dependency, guards: readGuards(dependency) }] as const];
    }));

    // A scheduled event keeps its pending due game time in a scalar state field of its own, after the declared
    // fields, so replay, checkpoints and recovery carry it like any state. 0 means nothing is pending.
    const dueFields = new Map<string, number>();
    let nextFieldCode = Math.max(0, ...[...game.fields, ...game.targets].map(item => item.fieldCode ?? 0));
    for (const name of names) {
      const uses = dependencies.get(name)?.guards.filter(guard => callKind(guard) === "due") ?? [];
      if (uses.length > 1) fail(uses[1], "An event uses due() at most once.");
      if (!uses.length) continue;
      // User field names cannot contain "__", so this name never collides with a declared one.
      game.fields.push({
        name: `${name}__due`, scope: "local", section: "state", initializer: { kind: "literal", value: 0 },
        ownerClass: game.classInfo!.code, fieldCode: ++nextFieldCode, codecKind: "number", min: 0, max: maxU32, value: 0,
      });
      if (game.fields.length > maxEntries) {
        fail(uses[0], `At most ${maxEntries} scalar fields are supported per class, due times of scheduled events included.`);
      }
      dueFields.set(name, game.fields.length);
    }
    const scheduled = new Set<string>();

    for (const name of names) {
      const event = events.get(name)!;
      const [, first, second, third, fourth] = event.arguments;
      if (event.arguments.length === 2) {
        const stable = flatten(first, call => {
          switch (callKind(call)) {
            case "FlagField.raise":
              return { code: contributionCode(call, "flag"), value: 1 };
            case "GCounterField.add":
              return { code: contributionCode(call, "counter"), value: u32(call.arguments[0], "counter contribution", 1) };
            default:
              fail(call, "A stable event must raise a flag or add to a counter.");
          }
        }, 1);
        if (stable.length !== 1) fail(first, "A stable event must make exactly one contribution.");
        game.operations.push({ name, predicate: 0, apply: [], reconcile: [], contribution: stable[0], sourceNode: event });
        continue;
      }
      if (event.arguments.length !== 4 && event.arguments.length !== 5) fail(event, "Unsupported event registration.");
      const captures = fourth && binding(first);
      const { dependency, guards } = dependencies.get(name)!;
      const due = dueFields.get(name);
      const inputWords = [...captures?.slots.values() ?? []]
        .reduce((words, slot) => words + (slot.descriptor.payloadWord ? slot.descriptor.count : 0), 0);
      if (due !== undefined && inputWords) {
        fail(dependency, `Scheduled event "${name}" cannot record inputs: its board submits it without an adapter.`);
      }
      const predicates = guards.map((guard, index) => {
        const predicateName = `${name}Dependency${guards.length > 1 ? index + 1 : ""}`;
        if (callKind(guard) === "elapsed") {
          game.predicates.push({ name: predicateName, source: "time", code: 0, value: milliseconds(guard.arguments[0]) });
          return game.predicates.length;
        }
        if (callKind(guard) === "due") {
          game.predicates.push({ name: predicateName, source: "due", code: due!, value: 0 });
          return game.predicates.length;
        }
        const guardOwner = memberOwner(guard);
        const guardField = scalarCode(guardOwner);
        if (guardField === undefined) {
          if (targetCode(guardOwner) !== undefined)
            fail(guard, "Tentative event dependencies currently require scalar fields.");
          fail(guard, "Test a numeric scalar field on this device class.");
        }
        const threshold = operand(guard.arguments[0], captures);
        game.predicates.push({ name: predicateName, source: "field", code: guardField, ...threshold });
        return game.predicates.length;
      });
      // schedule(event, delay) and cancel(event) write the named event's due-time field.
      const dueCode = (call: ts.CallExpression): number => {
        if (memberOwner(call) !== definition) fail(call, "Schedule events of this device class.");
        const target = nameOf(call.arguments[0], "scheduled event name");
        const code = dueFields.get(target);
        if (code === undefined) {
          fail(call.arguments[0], `Event "${target}" is not a scheduled event of this class; guard it with due().`);
        }
        scheduled.add(target);
        return code;
      };
      const readAction = (call: ts.CallExpression): Action => {
        const kind = callKind(call);
        if (kind === "DeviceClass.schedule") {
          const delay = milliseconds(call.arguments[1]);
          if (delay < minScheduleDelay) fail(call.arguments[1], `A schedule delay must be at least ${minScheduleDelay} ms.`);
          return { code: dueCode(call), kind: "schedule", value: delay };
        }
        if (kind === "DeviceClass.cancel") return { code: dueCode(call), kind: "set", value: 0 };
        const code = updateCode(call);
        const value = call.arguments[0];
        if (!value) fail(call, "A field update requires an operand.");
        switch (kind) {
          case "U32Field.set": return { code, kind: "set", ...operand(value, captures) };
          case "U32Field.add": return { code, kind: "add", ...operand(value, captures) };
          case "U32Field.subtract": return { code, kind: "subtract", ...operand(value, captures) };
          case "U32Field.subtractClamped": return { code, kind: "subtractClamped", ...operand(value, captures) };
          default: fail(call, "Use a u32 field set, add, subtract, or subtractClamped action, schedule, or cancel.");
        }
      };
      // A scheduled event consumes its pending time before its own actions, which may schedule it again.
      // The merge leaves it: a replay that fails the guard must not drop a time scheduled since.
      const apply: Action[] = [
        ...due !== undefined ? [{ code: due, kind: "set" as const, value: 0 }] : [],
        ...flatten(fourth ? third : second, readAction, maxElements),
      ];
      const reconcile = flatten(fourth ?? third, readAction, maxElements);
      // Timers, due() and schedule() read the event's recorded game time, the payload word after the inputs.
      const timed = guards.some(guard => callKind(guard) === "elapsed" || callKind(guard) === "due") ||
        [...apply, ...reconcile].some(action => action.kind === "schedule");
      if (timed && inputWords + 1 > maxInputWords) {
        fail(dependency, `A timed event records its game time in one payload word; at most ${maxInputWords - 1} recorded input words remain.`);
      }
      game.operations.push({
        name, predicate: predicates[0],
        ...(predicates.length > 1 ? { predicates } : {}),
        sourceNode: dependency,
        apply,
        reconcile,
        captures: captures && [...captures.slots.values()].map(slot => slot.descriptor),
        rejectOnSubmit: true,
        ...(timed ? { timed } : {}),
        ...(due !== undefined ? { due } : {}),
      });

    }

    for (const name of dueFields.keys()) {
      if (!scheduled.has(name)) fail(dependencies.get(name)!.dependency, `Event "${name}" uses due() but no event schedules it.`);
    }

  }

  return games.map(({ definition, game }) => {
    game.bundleKeys = bundleKeys;
    game.package = metadata;
    // Only the singleton's row supplies environment keys; other classes never see them.
    const reads = [...game.fields, ...game.targets]
      .filter(field => field.scope !== "environment" || game.classInfo!.singleton)
      .flatMap(field => field.initializer?.kind === "bundle" ? [field.initializer.key] : []);
    game.requiredKeys = [...new Set(reads)].sort((a, b) => a - b);
    // A card has no radio: it never sees environment fields, so a proxied class carries only its own.
    game.targets = [...game.proxied ? [] : environmentTargets,
      ...game.targets.filter(target => target.scope !== "environment")];
    if (game.targets.length > maxEntries) fail(definition, `At most ${maxEntries} visible monotonic fields are supported.`);
    lowerEvents(definition, game);
    game.requiredRoot = requiredRoot;
    // Under a mini root each device commits its own events in admission order, so a merge never runs there.
    // In a pausable (discard) game a skipped event can fail later guards at commitment, so merges do run there.
    if (requiredRoot === "mini" && !allowPause) {
      for (const operation of game.operations) {
        // A scheduled event's injected consumption of its due time is not part of the author's action.
        const authored = operation.due !== undefined ? operation.apply.slice(1) : operation.apply;
        if (JSON.stringify(operation.reconcile) === JSON.stringify(authored)) continue;
        const node = operation.sourceNode ?? definition;
        diagnostics.push({
          file: node.getSourceFile(), start: node.getStart(), length: node.getWidth(),
          code: mergeNeverRunsCode, source: "GAME", category: ts.DiagnosticCategory.Warning,
          messageText: `The merge action of "${operation.name}" runs only under a full root: in a mini package each ` +
            'device commits its own events in the order it admitted them. Export ' +
            'definePackage({ root: "full", classes: [...] }) for root reconciliation.',
        });
      }
    }
    return game;
  });
}
