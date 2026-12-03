import { operationPredicates, type NativeGame, type Action, type Predicate, type Field, type Target } from "./native-model.js";

/** Executable game code, not an action table. Numeric IDs match the wire ABI. */
export function runtimeGameSource(game: NativeGame): string {
  const lines = [
    '// Generated executable Bayou game. State and transaction validation remain native.',
    '(function(api) {',
    // Untimed games keep their former bytes; only timers need the recorded game time.
    `  var n = { read: api.read, capture: api.capture, set: api.set, add: api.add, subtract: api.subtract, subtractClamped: api.subtractClamped${
      game.operations.some(operation => operation.timed) ? ", eventTime: api.eventTime" : ""} };`,
    `  api.configure(${!!game.classInfo}, ${game.classInfo?.code ?? 1});`,
  ];
  for (const [index, field] of game.fields.entries()) {
    // Setup is supplied by the session before a replica is constructed. Literal
    // defaults are also registered, so legacy defineGame needs no setup record.
    lines.push(`  api.field(${JSON.stringify(definition(game, field, index))});`);
  }
  for (const [index, target] of game.targets.entries()) {
    lines.push(`  api.target(${JSON.stringify(definition(game, target, index))}, ${target.kind === "flag" ? 0 : 2});`);
  }
  for (const [index, operation] of game.operations.entries()) {
    const threshold = operationPredicates(game, operation).find(p => p.source === "target");
    const stable = operation.contribution;
    lines.push(`  api.event(${index + 1}, ${!!operation.rejectOnSubmit}, ${stable ? threshold ? 2 : 1 : 0}, ${stable ? stable.code - 1 : 255}, ${stable?.value ?? 0}, ${threshold ? threshold.code - 1 : 255}, ${threshold?.value ?? 0});`);
    for (const capture of operation.captures ?? []) {
      lines.push(`  api.captureDefinition(${index + 1}, ${capture.code}, ${capture.min}, ${capture.max}, ${capture.count}, ${capture.payloadWord ?? 0});`);
    }
    if (operation.timed) lines.push(`  api.recordTime(${index + 1});`);
    if (operation.due !== undefined) lines.push(`  api.schedule(${index + 1}, ${operation.due - 1});`);
  }
  lines.push('  api.install(function(event, phase) {', '    switch (event) {');
  for (const [index, operation] of game.operations.entries()) {
    lines.push(`    case ${index + 1}:`);
    const guards = operationPredicates(game, operation).filter(p => p.source !== "target");
    lines.push('      if (phase === 0) {');
    lines.push(`        return ${guards.map(guard).join(' && ') || 'true'};`, '      }');
    lines.push('      if (phase === 1) {');
    for (const action of operation.apply) lines.push(`        ${statement(action)}`);
    lines.push('      } else {');
    for (const action of operation.reconcile) lines.push(`        ${statement(action)}`);
    lines.push('      }', '      return true;');
  }
  lines.push('    default: return false;', '    }', '  });', '})(__mjaculusModules["tet-bayou"]);', '');
  return lines.join('\n');
}

function guard(predicate: Predicate): string {
  if (predicate.source === "time") return `n.eventTime() >= ${operand(predicate)}`;
  // Due: a time is pending and the event's recorded game time has reached it.
  if (predicate.source === "due") return `n.read(${predicate.code - 1}) >= 1 && n.eventTime() >= n.read(${predicate.code - 1})`;
  return `n.read(${predicate.code - 1}) >= ${operand(predicate)}`;
}

function operand(item: Action | Predicate): string {
  if (item.valueField) return `n.read(${item.valueField - 1})`;
  if (item.capture) return `n.capture(${item.capture}, ${item.element ?? 0})`;
  return String(item.value);
}

function statement(action: Action): string {
  // The native add fails the action past u32, so a schedule beyond the clock never takes effect.
  if (action.kind === "schedule") return `n.set(${action.code - 1}, n.eventTime()); n.add(${action.code - 1}, ${action.value});`;
  return `n.${action.kind}(${action.code - 1}, ${operand(action)});`;
}

// Declared scopes in the order of the reference backend's FieldBinding: local 1 through environment 4.
const scopeCodes = { local: 1, neighborhood: 2, global: 3, environment: 4 } as const;

// Metadata describes storage/setup only. There are deliberately no action opcodes.
// Bundle initializers carry the stable setup key. Environment fields are external
// in every class, the singleton included: the root resolves them once per session.
// The last word is the declared scope, which tells a board what to publish
// (tet/docs/publications.md); a field without one is local.
function definition(game: NativeGame, field: Field | Target, index: number): number[] {
  const init = field.initializer ?? { kind: "literal", value: "value" in field ? field.value : 0 };
  const min = "kind" in field ? 0 : field.min ?? 0;
  const max = "kind" in field ? field.kind === "flag" ? 1 : 0xffff_ffff : field.max ?? 0xffff_ffff;
  return [index, min, max, init.kind === "literal" ? 0 : init.kind === "random" ? 1 : 2,
    init.kind === "literal" ? init.value : init.kind === "random" ? init.min : init.key,
    init.kind === "random" ? init.max : 0,
    (field.ownerClass ?? 0) * 65536 + (field.fieldCode ?? index + 1),
    Number(field.scope === "environment" || (!!game.classInfo && field.ownerClass !== game.classInfo.code)),
    Number(field.section === "info"),
    scopeCodes[field.scope ?? "local"]];
}
