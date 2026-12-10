// The Wasm core at the workspace's limits, called the way the browser store calls it
// (docs/workspace.md#one-core-multiple-hosts): a 32 KiB background image plus setups and sessions until the
// workspace refuses more (128 KiB decoded, a snapshot near 256 KiB of hex), and a full-size
// image command (near 72 KiB) against that snapshot. Strings passed on the Emscripten stack
// corrupted memory here, so this guards the heap path in web/browser-store.js.
// Usage: node admin/test/wasm-store.mjs WASM_BUILD/web
import assert from 'node:assert/strict';
import {resolve} from 'node:path';
import {pathToFileURL} from 'node:url';

const web = pathToFileURL(resolve(process.argv[2] ?? '')).href;
const { default: createCore } = await import(web + '/core.js');
const { execute } = await import(web + '/browser-store.js');
const core = await createCore();

let snapshot = '';
const run = command => {
  const result = JSON.parse(execute(core, snapshot, command));
  if (result.status === 200 && result.changed) snapshot = result.snapshot;
  return result;
};
const revision = () => run('op=list').state.revision;

const image = 'ff'.repeat(32768);
const saveImage = id => run(`op=save-map&revision=${revision()}&id=${id}&name=Field&placements=020000000001+5000+5000&image=${image}&image-type=image%2Fjpeg`);
assert.equal(saveImage('').status, 200);

// 32 devices with long rows: just under the 4096-byte assignment limit per setup.
const rows = [];
for (let d = 1; d <= 32; d++) {
  let line = '0200000000' + d.toString(16).padStart(2, '0');
  for (let k = 0; line.length < 120; k++) line += ` k${k}=${d}`;
  rows.push(line);
}

const assignments = encodeURIComponent(rows.join('\n'));
for (let i = 0; i < 16; i++) {
  const saved = run(`op=save-setup&revision=${revision()}&id=&name=Setup+${i}&game=g&assignments=${assignments}`);
  assert.equal(saved.status, 200, saved.error);
}

// Sessions freeze a copy of their setup; add them until the workspace is full.
let refused;
for (let i = 0; i < 32 && !refused; i++) {
  const created = run(`op=create-session&revision=${revision()}&name=Session+${i}&seed=${i}&setup=setup-2`);
  if (created.status !== 200) refused = created;
}

assert.ok(refused, 'the workspace never filled up');
assert.match(refused.error, /Workspace capacity reached/);
assert.ok(snapshot.length > 262144 - 2 * 8192, `snapshot ${snapshot.length} is not near the limit`);

// At the limit every operation still answers sanely, the full image included.
const listed = run('op=list');
assert.equal(listed.status, 200);
assert.equal(listed.state.maps[0].image.size, 32768);
assert.equal(run('op=map-image&id=map-1').artifact, image);
assert.equal(saveImage('map-1').status, 200);
assert.equal(run('op=map-image&id=map-1').artifact, image);

console.log(`wasm store at limits: snapshot ${snapshot.length} hex characters, ${listed.state.setups.length} setups, ${listed.state.sessions.length} sessions`);
