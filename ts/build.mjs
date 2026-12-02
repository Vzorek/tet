// Builds one game version from a manifest into a game package.
//
// Usage: node build.mjs <manifest.json> <output dir> [node_modules dir] [C++ namespace]
//
// Output:
//   package.bin   the game package (see include/bricks/tet/package.hpp)
//   package.json  readable descriptor, with the package id
//   package.hpp   the package embedded as C++, for host tests and test firmware
//   bundles/      each bundle's JavaScript, for inspection
import fs from 'node:fs';
import { lowerScript, firmwareInterfacePlugin } from './mquickjs.mjs';
import path from 'node:path';
import { createHash } from 'node:crypto';
import { createRequire } from 'node:module';
import { fileURLToPath, pathToFileURL } from 'node:url';

const [manifestFile, outputDir, modulesDir, namespace = 'tet_generated'] = process.argv.slice(2);
const require = createRequire(modulesDir ? path.join(path.resolve(modulesDir), '../package.json') : import.meta.url);
const { build } = require('esbuild');
const ts = require('typescript');

const fail = message => { throw Error(message); };
const runtime = fileURLToPath(new URL('./runtime.js', import.meta.url));

if (!/^[a-zA-Z_][a-zA-Z0-9_]*$/.test(namespace)) fail('invalid namespace');

// Manifest

const root = path.dirname(path.resolve(manifestFile));
const manifest = JSON.parse(fs.readFileSync(manifestFile, 'utf8'));

if (manifest.formatVersion !== 'tet-game-1') fail('unsupported manifest format');

const { name, revision, pausedEvents = 'discard', root: requiredRoot = 'mini' } = manifest.game ?? {};

if (typeof name !== 'string' || !name) fail('missing game name');
if (!Number.isInteger(revision) || revision < 0 || revision > 0xffffffff) fail('invalid game revision');
if (!['keep', 'discard'].includes(pausedEvents)) fail('pausedEvents must be keep or discard');

if (!['mini', 'full'].includes(requiredRoot)) fail('game.root must be mini or full');

const state = path.resolve(root, manifest.state);
const classes = Object.entries(manifest.classes ?? {});
const entries = new Map(classes.map(([className, spec]) => [className, path.resolve(root, spec.entry)]));

if (!classes.length) fail('game has no classes');

// Type check

const configPath = ts.findConfigFile(root, ts.sys.fileExists, 'tsconfig.json') ?? fail('missing tsconfig');
const config = ts.readConfigFile(configPath, ts.sys.readFile);

if (config.error) fail('invalid tsconfig');

const parsed = ts.parseJsonConfigFileContent(config.config, ts.sys, path.dirname(configPath));
const program = ts.createProgram(parsed.fileNames, parsed.options);
const diagnostics = [...parsed.errors, ...ts.getPreEmitDiagnostics(program)];

if (diagnostics.length)
  fail(ts.formatDiagnosticsWithColorAndContext(diagnostics, {
    getCanonicalFileName: x => x, getCurrentDirectory: () => root, getNewLine: () => '\n',
  }));

// Bundles

// Records every native call so the build learns what a bundle declares.
const probeStub = `
const probe = globalThis.__tetProbe;
export const choice = (name, allowed) => { probe.choices.push({ name, allowed }); return allowed[0]; };
export const defineState = json => { probe.schemas.push(json); };
export const className = name => { probe.classNames.push(name); };
export const install = () => { probe.installs++; };
export const timed = () => {};
export const observe = () => false;
`;

const entryFor = (className, adapter) => ({
  contents: `import ${JSON.stringify(entries.get(className))};\nimport ${JSON.stringify(adapter)};\n`,
  resolveDir: root,
  sourcefile: 'entry.js',
});

const common = { absWorkingDir: root, bundle: true, write: false, format: 'esm', platform: 'neutral', target: 'es2022' };

// Device bundle: the runtime is the firmware module `tet`.
async function bundleFor(className, adapter) {
  const result = await build({
    ...common,
    stdin: entryFor(className, adapter),
    metafile: true,
    format: 'iife',
    target: 'esnext',
    plugins: [firmwareInterfacePlugin()],
  });

  const inputs = Object.keys(result.metafile.inputs).map(p => path.resolve(root, p));

  if (!inputs.includes(state)) fail(`${className}: class must import the shared state definition`);

  for (const [other, filename] of entries)
    if (other !== className && inputs.includes(filename)) fail(`${className}: imports class ${other}`);

  return { code: lowerScript(ts, result.outputFiles[0].text), inputs };
}

// Probe: the same bundle with the real runtime and a recording native stub, run in Node.
async function probeFor(className, adapter, index) {
  const result = await build({
    ...common,
    stdin: entryFor(className, adapter),
    plugins: [{ name: 'tet-probe', setup(b) {
      b.onResolve({ filter: /(\/interface|^tet)$/ }, () => ({ path: runtime }));
      b.onResolve({ filter: /^tet-native$/ }, () => ({ path: 'tet-native', namespace: 'tet-probe' }));
      b.onLoad({ filter: /.*/, namespace: 'tet-probe' }, () => ({ contents: probeStub, loader: 'js' }));
    } }],
  });

  const directory = path.join(outputDir, '.probe');
  fs.mkdirSync(directory, { recursive: true });

  const file = path.join(directory, `${index}.mjs`);
  fs.writeFileSync(file, result.outputFiles[0].text);

  const probe = { choices: [], schemas: [], classNames: [], installs: 0 };
  globalThis.__tetProbe = probe;

  try {
    await import(pathToFileURL(file).href);
  } finally {
    delete globalThis.__tetProbe;
    fs.rmSync(file);
  }

  if (probe.classNames.length !== 1 || probe.classNames[0] !== className)
    fail(`${className}: bundle registers class ${probe.classNames.join(', ') || 'none'}`);

  if (probe.schemas.length !== 1 || probe.installs !== 1) fail(`${className}: incomplete device definition`);

  const choices = [];

  for (const choice of probe.choices) {
    const known = choices.find(c => c.name === choice.name);

    if (!known) choices.push(choice);
    else if (JSON.stringify(known.allowed) !== JSON.stringify(choice.allowed))
      fail(`${className}: choice ${choice.name} declared with different values`);
  }

  return { schema: probe.schemas[0], choices };
}

const descriptors = [];
const bundles = [];
let schema;

for (const [className, spec] of classes) {
  let choices;

  for (const [hardware, adapterEntry] of Object.entries(spec.adapters ?? {})) {
    const adapter = path.resolve(root, adapterEntry);
    const bundle = await bundleFor(className, adapter);
    const probe = await probeFor(className, adapter, bundles.length);

    if (schema !== undefined && probe.schema !== schema) fail(`${className}: state definition differs`);
    schema = probe.schema;

    if (choices !== undefined && JSON.stringify(probe.choices) !== JSON.stringify(choices))
      fail(`${className}: adapters declare different choices`);
    choices = probe.choices;

    bundles.push({ class: className, hardware, ...bundle });
  }

  if (choices === undefined) fail(`${className}: class has no adapters`);
  descriptors.push({ name: className, choices });
}

fs.rmSync(path.join(outputDir, '.probe'), { recursive: true, force: true });

// Package

const parts = [];
const put = (value, width) => { const b = Buffer.alloc(width); b.writeUIntLE(value, 0, width); parts.push(b); };
const putString = (text, width) => {
  const bytes = Buffer.from(text, 'utf8');
  if (bytes.length >= 2 ** (8 * width)) fail('package field too long');
  put(bytes.length, width);
  parts.push(bytes);
};
const putCount = items => { if (items.length > 0xffff) fail('package list too long'); put(items.length, 2); };

put('G'.charCodeAt(0), 1);
put(2, 1);
putString(name, 2);
put(revision, 4);
put(pausedEvents === 'discard' ? 1 : 0, 1);
put(requiredRoot === 'full' ? 1 : 0, 1);
putString(schema, 4);

putCount(descriptors);
for (const descriptor of descriptors) {
  putString(descriptor.name, 2);
  putCount(descriptor.choices);

  for (const choice of descriptor.choices) {
    putString(choice.name, 2);
    putCount(choice.allowed);
    for (const value of choice.allowed) putString(value, 2);
  }
}

putCount(bundles);
for (const bundle of bundles) {
  putString(bundle.class, 2);
  putString(bundle.hardware, 2);
  putString(bundle.code, 4);
}

const bytes = Buffer.concat(parts);
const id = createHash('sha256').update(bytes).digest('hex').slice(0, 16);

// Output

fs.mkdirSync(path.join(outputDir, 'bundles'), { recursive: true });
fs.writeFileSync(path.join(outputDir, 'package.bin'), bytes);

for (const bundle of bundles)
  fs.writeFileSync(path.join(outputDir, 'bundles', `${bundle.class}.${bundle.hardware}.js`), bundle.code);

fs.writeFileSync(path.join(outputDir, 'package.json'), JSON.stringify({
  id, name, revision, pausedEvents, root: requiredRoot, size: bytes.length, schema: JSON.parse(schema), classes: descriptors,
  bundles: bundles.map(b => ({
    class: b.class, hardware: b.hardware, size: Buffer.byteLength(b.code),
    inputs: b.inputs.filter(p => fs.existsSync(p)).map(p => path.relative(root, p)),
  })),
}, null, 2));

const rows = [];
for (let i = 0; i < bytes.length; i += 24) rows.push('    ' + [...bytes.subarray(i, i + 24)].join(', ') + ',');

fs.writeFileSync(path.join(outputDir, 'package.hpp'), [
  '#pragma once',
  '',
  '#include <cstdint>',
  '',
  `namespace ${namespace} {`,
  '',
  `/// Game package ${JSON.stringify(name)} revision ${revision}, generated by ts/build.mjs.`,
  `inline constexpr std::uint64_t id = 0x${id}ULL;`,
  `inline constexpr std::uint8_t package[] = {`,
  ...rows,
  '};',
  '',
  `} // namespace ${namespace}`,
  '',
].join('\n'));
