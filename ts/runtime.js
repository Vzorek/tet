// Firmware module `tet`, imported by every game bundle. Definitions and
// declarative operations stay in JS; materialized LVars, commit ordering and
// replication live in C++. The build evaluates bundles with a stub `tet-native`
// to extract class descriptors, so every declaration passes through native.
import * as native from 'tet-native';
const fieldInfo = new WeakMap();
const actions = new WeakSet();
const thresholds = new WeakSet();
let schema;
let role;
let output = {};
let hardware;
const handlers = new Map();
const action = value => { actions.add(value); return Object.freeze(value); };
const threshold = value => { thresholds.add(value); return Object.freeze(value); };
const finite = n => {
  if (!Number.isSafeInteger(n)) throw Error('expected a safe integer');
  return n;
};
const levelOf = (info, level) => {
  if (finite(level) < 1 || level > info.max) throw Error('level out of range');
  return level;
};
function uniqueStrings(members, message) {
  if (!Array.isArray(members) || !members.length || members.some(m => typeof m !== 'string') || new Set(members).size !== members.length)
    throw Error(message);
  return [...members];
}
function field(kind, options) {
  const info = { kind, ...options, path: null };
  const operation = (op, value) => {
    if (info.path === null) throw Error('field must be declared in defineState first');
    return action({ path: info.path, kind: op, value });
  };
  const query = (op, value) => {
    if (info.path === null) throw Error('field must be declared in defineState first');
    return threshold({ path: info.path, kind: op, value });
  };
  const result = kind === 'set' ? {
    include: member => { if (!info.members.includes(member)) throw Error('unknown set member'); return operation('include', member); },
    contains: member => result.containsAll([member]),
    containsAll: members => { if (!Array.isArray(members) || members.some(m => !info.members.includes(m))) throw Error('unknown threshold member'); return query('containsAll', [...members]); },
  } : kind === 'flag' ? {
    raise: () => operation('raise', true), raised: () => query('raised', true),
  } : kind === 'maximum' ? {
    advanceTo: value => operation('advanceTo', finite(value)), atLeast: value => query('atLeast', finite(value)),
  } : kind === 'network' ? {
    connect: (a, b) => {
      if (a === b || !info.members.includes(a) || !info.members.includes(b)) throw Error('connect needs two different nodes');
      return operation('connect', [a, b]);
    },
    connected: nodes => { if (!Array.isArray(nodes) || nodes.some(n => !info.members.includes(n))) throw Error('unknown network node'); return query('connected', [...nodes]); },
  } : kind === 'levels' ? {
    reach: level => operation('reach', levelOf(info, level)),
    reachedBy: (devices, level) => {
      if (finite(devices) < 0) throw Error('negative device count');
      return query('reachedBy', { devices, level: levelOf(info, level) });
    },
  } : {
    add: value => { if (finite(value) < 0) throw Error('negative counter increment'); return operation('add', value); },
    atLeast: value => query('atLeast', finite(value)),
  };
  fieldInfo.set(result, info);
  return Object.freeze(result);
}
export const LVar = {
  set(members) {
    return field('set', { members: uniqueStrings(members, 'set needs unique string members') });
  },
  flag: () => field('flag', {}),
  maximum({ min, max }) {
    finite(min); finite(max);
    if (min > max) throw Error('invalid maximum bounds');
    return field('maximum', { min, max });
  },
  counter({ maxPerWriter }) {
    if (finite(maxPerWriter) < 0) throw Error('invalid counter limit');
    return field('counter', { maxPerWriter });
  },
  network(nodes) {
    const members = uniqueStrings(nodes, 'network needs unique string nodes');
    if (members.length > 256) throw Error('network has too many nodes');
    return field('network', { members });
  },
  levels({ max }) {
    if (finite(max) < 1) throw Error('invalid level limit');
    return field('levels', { max });
  },
  record(fields) { const record = Object.freeze({ ...fields }); fieldInfo.set(record, { kind: 'record' }); return record; },
};
export function defineState(fields) {
  if (schema) throw Error('only one global state definition is allowed');
  schema = [];
  function visit(record, parent) {
    for (const key of Object.keys(record).sort()) {
      if (!key || key.includes('.')) throw Error('invalid field name');
      const value = record[key];
      const info = fieldInfo.get(value);
      if (!info) throw Error('global state must consist of LVars');
      const path = parent ? `${parent}.${key}` : key;
      if (info.kind === 'record') visit(value, path);
      else {
        if (info.path !== null) throw Error('field reused');
        info.path = path;
        schema.push({ ...info });
      }
    }
  }
  visit(fields, '');
  native.defineState(JSON.stringify(schema));
  return Object.freeze({ ...fields });
}
export function configuredChoice(name, allowed) {
  if (typeof name !== 'string' || !Array.isArray(allowed) || !allowed.length || allowed.some(v => typeof v !== 'string'))
    throw Error('invalid configured choice');
  // allowed is passed only so the build probe can record it.
  const value = native.choice(name, [...allowed]);
  if (!allowed.includes(value)) throw Error(`invalid configuration: ${name}`);
  return value;
}
export function defineDeviceClass(name, { events }) {
  if (role || !Array.isArray(events) || new Set(events).size !== events.length) throw Error('invalid device class');
  role = name;
  native.className(name);
  return Object.freeze({
    on(event, op) {
      if (!events.includes(event) || handlers.has(event) || !actions.has(op)) throw Error('invalid declarative handler');
      handlers.set(event, op);
    },
    render(outputs) { output = Object.freeze({ ...outputs }); },
    derive() { throw Error('device derivations are not implemented yet'); },
  });
}
export const operations = {
  together(...steps) { if (steps.some(s => !actions.has(s))) throw Error('invalid operation'); return action({ kind: 'together', steps }); },
  after() { throw Error('durable suspended continuations are not implemented yet'); },
};
export function all(...items) {
  if (items.some(q => !thresholds.has(q))) throw Error('invalid threshold');
  return threshold({ kind: 'all', items });
}
const outputs = new WeakSet();
export const render = {
  choose(query, established, pending) {
    if (!thresholds.has(query)) throw Error('invalid render threshold');
    const result = Object.freeze({ query, established, pending }); outputs.add(result); return result;
  },
};
function established(query) {
  return query.kind === 'all' ? query.items.every(established) : native.observe(JSON.stringify(query));
}
export function defineAdapter(adapter) {
  if (hardware || !role || !schema || typeof adapter.render !== 'function') throw Error('invalid adapter');
  for (const event of Object.values(adapter.inputs))
    if (!handlers.has(event)) throw Error(`adapter maps to unhandled event ${event}`);
  hardware = adapter;
  native.install(
    event => {
      const logical = hardware.inputs[event];
      if (logical === undefined) return '[]';
      const flatten = op => op.kind === 'together' ? op.steps.flatMap(flatten) : [op];
      return JSON.stringify(flatten(handlers.get(logical)));
    },
    paused => {
      const logical = {};
      for (const [name, expr] of Object.entries(output)) {
        if (!outputs.has(expr)) throw Error('invalid output expression');
        logical[name] = established(expr.query) ? expr.established : expr.pending;
      }
      return JSON.stringify(hardware.render(Object.freeze(logical), Object.freeze({ paused })));
    },
  );
}
