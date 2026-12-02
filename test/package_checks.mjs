// Checks build.mjs output: package id integrity and per-bundle isolation.
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';
import os from 'node:os';
import { fileURLToPath } from 'node:url';
import { spawnSync } from 'node:child_process';

for (const directory of process.argv.slice(2)) {
  const descriptor = JSON.parse(fs.readFileSync(path.join(directory, 'package.json'), 'utf8'));
  const bytes = fs.readFileSync(path.join(directory, 'package.bin'));

  assert.equal(descriptor.id, createHash('sha256').update(bytes).digest('hex').slice(0, 16), 'id is the package hash');
  assert.equal(descriptor.size, bytes.length);
  assert.equal(bytes[1], 2, 'package version includes root requirement');
  assert(['mini', 'full'].includes(descriptor.root));
  const rootOffset = 2 + 2 + Buffer.byteLength(descriptor.name) + 4 + 1;
  assert.equal(bytes[rootOffset], descriptor.root === 'full' ? 1 : 0);

  const header = fs.readFileSync(path.join(directory, 'package.hpp'), 'utf8');
  assert(header.includes(`0x${descriptor.id}ULL`), 'C++ header carries the package id');

  for (const bundle of descriptor.bundles) {
    const name = `${bundle.class}.${bundle.hardware}`;
    const code = fs.readFileSync(path.join(directory, 'bundles', `${name}.js`), 'utf8');
    const classInputs = bundle.inputs.filter(input => input.startsWith(`classes${path.sep}`));

    assert.equal(classInputs.length, 1, `${name}: exactly one class implementation is bundled`);
    assert(!code.includes('tet-native'), `${name}: the runtime stays in firmware`);
    assert(bytes.includes(Buffer.from(code)), `${name}: the package embeds the bundle`);
  }
}

// Exercise manifest parsing as well as binary decoding: a full requirement must
// survive the real build and invalid requirement spellings must fail early.
const fixture = fileURLToPath(new URL('../design/lvars/button-door/', import.meta.url));
const temporary = fs.mkdtempSync(path.join(os.tmpdir(), 'tet-root-package-'));
try {
  const manifest = JSON.parse(fs.readFileSync(path.join(fixture, 'manifest.json'), 'utf8'));
  manifest.state = path.join(fixture, manifest.state);
  for (const spec of Object.values(manifest.classes)) {
    spec.entry = path.join(fixture, spec.entry);
    for (const key of Object.keys(spec.adapters)) spec.adapters[key] = path.join(fixture, spec.adapters[key]);
  }
  fs.writeFileSync(path.join(temporary, 'tsconfig.json'), JSON.stringify({
    extends: fileURLToPath(new URL('../design/lvars/tsconfig.json', import.meta.url)),
  }));
  const build = value => {
    manifest.game.root = value;
    const filename = path.join(temporary, 'manifest.json');
    fs.writeFileSync(filename, JSON.stringify(manifest));
    return spawnSync(process.execPath, [fileURLToPath(new URL('../ts/build.mjs', import.meta.url)),
      filename, path.join(temporary, 'out')], {encoding: 'utf8'});
  };
  const full = build('full');
  assert.equal(full.status, 0, full.stderr);
  const descriptor = JSON.parse(fs.readFileSync(path.join(temporary, 'out/package.json'), 'utf8'));
  const bytes = fs.readFileSync(path.join(temporary, 'out/package.bin'));
  assert.equal(descriptor.root, 'full');
  assert.equal(bytes[2 + 2 + Buffer.byteLength(descriptor.name) + 4 + 1], 1);
  for (const value of ['normal', 'Mini', null, 2]) {
    const invalid = build(value);
    assert.notEqual(invalid.status, 0);
    assert.match(invalid.stderr, /game.root must be mini or full/);
  }
} finally { fs.rmSync(temporary, {recursive: true, force: true}); }

console.log('Package build checks passed');
