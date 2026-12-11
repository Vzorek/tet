// Run after a Wasm build: node wasm_tests.mjs <tet_simulator.js> [native-report.json].
import {readFile, copyFile} from 'node:fs/promises';
import {resolve, dirname, join} from 'node:path';
import {pathToFileURL, fileURLToPath} from 'node:url';
import assert from 'node:assert/strict';
const modulePath = resolve(process.argv[2]);
// Emscripten emits ES modules with a .js suffix. A build tree need not have package.json.
const esmPath = join(dirname(modulePath), 'tet_simulator.test.mjs');
await copyFile(modulePath, esmPath);
const {default: createModule} = await import(pathToFileURL(esmPath));
const module = await createModule({wasmBinary: await readFile(join(dirname(modulePath), 'tet_simulator.wasm'))});
const hex = await readFile(fileURLToPath(new URL('../test/fixtures/package-partial-golden.hex', import.meta.url)), 'utf8');
const scenario = {seed:42,range:6,devices:[
  {name:'Referee',className:'referee',x:0,y:0},
  {name:'Red',className:'player',x:1.5,y:0,values:{team:0}},
  {name:'Rose',className:'player',x:3,y:0,values:{team:0}},
  {name:'Blue',className:'player',x:4.5,y:0,values:{team:1}},
]};
assert.equal(JSON.parse(module.inspectPackage(hex)).root, 'partial');
function play() {
  const sim = new module.TetSimulator(hex, JSON.stringify(scenario));
  try {
    const frame = () => JSON.parse(sim.readFrame());
    sim.advanceTo(3000);
    assert.equal(frame().devices[0].shown, 'open 1');
    assert.equal(frame().devices[1].shown, 'finished 0');
    assert.equal(sim.dispatch(1,'pick'), false);
    sim.command('start');
    sim.advanceTo(4000);
    assert.equal(sim.dispatch(1,'score'), false);
    for (let device=1; device<4; ++device) assert.equal(sim.dispatch(device,'pick'), true);
    sim.advanceTo(10000);
    for (let step=0; step<5; ++step) {
      assert.equal(sim.dispatch(1,'score'), true);
      assert.equal(sim.dispatch(2,'score'), true);
      sim.advanceTo(10200+200*step);
    }
    sim.advanceTo(31000);
    assert.equal(sim.dispatch(3,'claim'), false);
    assert.equal(sim.dispatch(1,'claim'), true);
    sim.advanceTo(41000);
    assert.equal(frame().devices[0].shown, 'open 0');
    for (const device of frame().devices) assert.equal(device.timelineEvents, 1);
    sim.command('pause');
    sim.advanceTo(42000);
    assert.equal(sim.dispatch(1,'pick'), false);
    assert.equal(sim.dispatch(0,'award-blue'), true);
    sim.advanceTo(52000);
    for (const device of frame().devices) {
      assert.equal(device.timelineEvents, 2);
      assert.equal(device.error, null);
    }
    assert.throws(()=>sim.advanceTo(51999));
    assert.throws(()=>sim.advanceTo(NaN));
    assert.throws(()=>sim.advanceTo(24*3600*1000+1), /a day/);
    assert.throws(()=>sim.dispatch(64,'pick'));
    assert.throws(()=>sim.move(1,Infinity,0));
    assert.throws(()=>sim.command('unknown'));
    sim.move(1,200,200);
    return {frame:frame(),trace:JSON.parse(sim.exportTrace())};
  } finally { sim.delete(); }
}
const report = play();
assert.deepEqual(report, play(), 'Wasm replay must reproduce state, hardware, and Schwi trace');
if (process.argv[3]) {
  const native = JSON.parse(await readFile(process.argv[3], 'utf8'));
  assert.deepEqual(report, native, 'Wasm must match native state, hardware, and Schwi trace');
}
for (const patch of [{devices:[]}, {pollMs:-1}, {range:-1}, {loss:0.1}])
  assert.throws(()=>new module.TetSimulator(hex,JSON.stringify({...scenario,...patch})));
// A device declares its class itself, so a second device of the root's singleton class is a valid scenario:
// its own node takes no class, as a physical device would, instead of the scenario being rejected.
{
  const sim = new module.TetSimulator(hex, JSON.stringify({...scenario, devices:[...scenario.devices, scenario.devices[0]]}));
  try {
    sim.advanceTo(3000);
    const extra = JSON.parse(sim.readFrame()).devices[4];
    assert.equal(extra.status, 'Unassigned');
    assert.match(extra.problem, /singleton class referee must be played by the root/);
  } finally { sim.delete(); }
}
console.log('Real TET Wasm round trip, replay and validation passed' + (process.argv[3] ? '; native state/hardware/trace parity passed' : ''));
