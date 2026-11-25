// Checks build.mjs output: package id integrity and per-bundle isolation.
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';

for (const directory of process.argv.slice(2)) {
  const descriptor = JSON.parse(fs.readFileSync(path.join(directory, 'package.json'), 'utf8'));
  const bytes = fs.readFileSync(path.join(directory, 'package.bin'));

  assert.equal(descriptor.id, createHash('sha256').update(bytes).digest('hex').slice(0, 16), 'id is the package hash');
  assert.equal(descriptor.size, bytes.length);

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

console.log('Package build checks passed');
