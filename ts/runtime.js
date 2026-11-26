// Firmware module `tet`, imported by every game bundle. Definitions and
// declarative operations stay in JS; materialized LVars, commit ordering and
// replication live in C++. The build evaluates bundles with a stub `tet-native`
// to extract class descriptors, so every declaration passes through native.
import * as native from 'tet-native';
// Identity registries live for one device definition. Unlike WeakMap/WeakSet,
// entries remain until the engine is destroyed; declarations are bounded by TET.
function IdentityMap() { this.keys = []; this.values = []; }
IdentityMap.prototype.set = function(key, value) {
  const i = this.keys.indexOf(key);
  if (i < 0) { this.keys.push(key); this.values.push(value); }
  else this.values[i] = value;
};
IdentityMap.prototype.get = function(key) { return this.values[this.keys.indexOf(key)]; };
IdentityMap.prototype.has = function(key) { return this.keys.indexOf(key) >= 0; };
function IdentitySet() { this.keys = []; }
IdentitySet.prototype.add = function(key) { if (!this.has(key)) this.keys.push(key); };
IdentitySet.prototype.has = function(key) { return this.keys.indexOf(key) >= 0; };
const freeze = Object.freeze || (value => value);
const safeInteger = n => typeof n === 'number' && isFinite(n) && Math.floor(n) === n && Math.abs(n) <= 9007199254740991;
const includes = (values, value) => values.indexOf(value) >= 0;
const copy = value => { const result = {}; for (const key of Object.keys(value)) result[key] = value[key]; return result; };
const fieldInfo = new IdentityMap();
const actions = new IdentitySet();
const thresholds = new IdentitySet();
let schema;
let role;
let output = {};
let hardware;
const handlers = new IdentityMap();
const action = value => { actions.add(value); return freeze(value); };
const threshold = value => { thresholds.add(value); return freeze(value); };
const finite = n => {
  if (!safeInteger(n)) throw Error('expected a safe integer');
  return n;
};
const levelOf = (info, level) => {
  if (finite(level) < 1 || level > info.max) throw Error('level out of range');
  return level;
};
function uniqueStrings(members, message) {
  if (!Array.isArray(members) || !members.length || members.some(m => typeof m !== 'string') || members.some((m, i) => members.indexOf(m) !== i))
    throw Error(message);
  return [...members];
}
function field(kind, options) {
  const info = copy(options); info.kind = kind; info.path = null;
  const operation = (op, value) => {
    if (info.path === null) throw Error('field must be declared in defineState first');
    return action({ path: info.path, kind: op, value });
  };
  const query = (op, value) => {
    if (info.path === null) throw Error('field must be declared in defineState first');
    return threshold({ path: info.path, kind: op, value });
  };
  const result = kind === 'set' ? {
    include: member => { if (!includes(info.members, member)) throw Error('unknown set member'); return operation('include', member); },
    contains: member => result.containsAll([member]),
    containsAll: members => { if (!Array.isArray(members) || members.some(m => !includes(info.members, m))) throw Error('unknown threshold member'); return query('containsAll', [...members]); },
  } : kind === 'flag' ? {
    raise: () => operation('raise', true), raised: () => query('raised', true),
  } : kind === 'maximum' ? {
    advanceTo: value => operation('advanceTo', finite(value)), atLeast: value => query('atLeast', finite(value)),
  } : kind === 'network' ? {
    connect: (a, b) => {
      if (a === b || !includes(info.members, a) || !includes(info.members, b)) throw Error('connect needs two different nodes');
      return operation('connect', [a, b]);
    },
    connected: nodes => { if (!Array.isArray(nodes) || nodes.some(n => !includes(info.members, n))) throw Error('unknown network node'); return query('connected', [...nodes]); },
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
  return freeze(result);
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
  record(fields) { const record = freeze(copy(fields)); fieldInfo.set(record, { kind: 'record' }); return record; },
};
export function defineState(fields) {
  if (schema) throw Error('only one global state definition is allowed');
  schema = [];
  function visit(record, parent) {
    for (const key of Object.keys(record).sort()) {
      if (!key || key.indexOf('.') >= 0) throw Error('invalid field name');
      const value = record[key];
      const info = fieldInfo.get(value);
      if (!info) throw Error('global state must consist of LVars');
      const path = parent ? `${parent}.${key}` : key;
      if (info.kind === 'record') visit(value, path);
      else {
        if (info.path !== null) throw Error('field reused');
        info.path = path;
        schema.push(copy(info));
      }
    }
  }
  visit(fields, '');
  native.defineState(JSON.stringify(schema));
  return freeze(copy(fields));
}
export function configuredChoice(name, allowed) {
  if (typeof name !== 'string' || !Array.isArray(allowed) || !allowed.length || allowed.some(v => typeof v !== 'string'))
    throw Error('invalid configured choice');
  // allowed is passed only so the build probe can record it.
  const value = native.choice(name, [...allowed]);
  if (!includes(allowed, value)) throw Error(`invalid configuration: ${name}`);
  return value;
}
export function defineDeviceClass(name, { events }) {
  if (role || !Array.isArray(events) || events.some((e, i) => events.indexOf(e) !== i)) throw Error('invalid device class');
  role = name;
  native.className(name);
  return freeze({
    on(event, op) {
      if (!includes(events, event) || handlers.has(event) || !actions.has(op)) throw Error('invalid declarative handler');
      handlers.set(event, op);
    },
    render(outputs) { output = freeze(copy(outputs)); },
    derive() { throw Error('device derivations are not implemented yet'); },
  });
}
export const operations = {
  together(...steps) { if (steps.some(s => !actions.has(s))) throw Error('invalid operation'); return action({ kind: 'together', steps }); },
  after() { throw Error('durable suspended continuations are not implemented yet'); },
};
const duration = ms => { if (finite(ms) <= 0) throw Error('expected a positive duration'); return ms; };
export const seconds = n => duration(n * 1000);
export const minutes = n => duration(n * 60000);
// Native remembers when a field changed only if something asks for it.
function markTimed(query) {
  if (!thresholds.has(query)) throw Error('invalid threshold');
  if (query.kind === 'all') query.items.forEach(markTimed);
  else if (query.kind !== 'since') native.timed(query.path);
}
export function since(query, ms) {
  markTimed(query);
  return threshold({ kind: 'since', query, duration: duration(ms) });
}
export const elapsed = ms => since(all(), ms);
const flows = new IdentitySet();
export function every(ms, sources = all(), amount = 1) {
  const list = Array.isArray(sources) ? [...sources] : [sources];
  list.forEach(markTimed);
  if (finite(amount) < 1) throw Error('expected a positive amount');
  const flow = freeze({ every: duration(ms), amount, sources: list });
  flows.add(flow);
  return flow;
}
export function total(counter, ...inflows) {
  const info = fieldInfo.get(counter);
  if (!info || info.kind !== 'counter' || info.path === null) throw Error('total needs a declared counter');
  if (inflows.some(f => !flows.has(f))) throw Error('invalid flow');
  native.timed(info.path);
  return freeze({
    atLeast(value) {
      if (finite(value) < 0) throw Error('negative threshold');
      return threshold({ kind: 'total', path: info.path, value, flows: inflows });
    },
  });
}
export function all(...items) {
  if (items.some(q => !thresholds.has(q))) throw Error('invalid threshold');
  return threshold({ kind: 'all', items });
}
const outputs = new IdentitySet();
export const render = {
  choose(query, established, pending) {
    if (!thresholds.has(query)) throw Error('invalid render threshold');
    const result = freeze({ query, established, pending }); outputs.add(result); return result;
  },
};
function established(query) {
  return query.kind === 'all' ? query.items.every(established) : native.observe(JSON.stringify(query));
}
export function defineAdapter(adapter) {
  if (hardware || !role || !schema || typeof adapter.render !== 'function') throw Error('invalid adapter');
  for (const event of Object.keys(adapter.inputs).map(key => adapter.inputs[key]))
    if (!handlers.has(event)) throw Error(`adapter maps to unhandled event ${event}`);
  hardware = adapter;
  native.install(
    event => {
      const logical = hardware.inputs[event];
      if (logical === undefined) return '[]';
      const flatten = op => op.kind === 'together' ? op.steps.reduce((result, step) => result.concat(flatten(step)), []) : [op];
      return JSON.stringify(flatten(handlers.get(logical)));
    },
    paused => {
      const logical = {};
      for (const [name, expr] of Object.keys(output).map(key => [key, output[key]])) {
        if (!outputs.has(expr)) throw Error('invalid output expression');
        logical[name] = established(expr.query) ? expr.established : expr.pending;
      }
      return JSON.stringify(hardware.render(freeze(logical), freeze({ paused })));
    },
  );
}
