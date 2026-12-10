// Optional authored-package checks:
// node integration_tests.mjs <tet_simulator.js> <full-claims/package.bin> [starter.tet-game]
import {readFile,copyFile} from 'node:fs/promises';
import {resolve,dirname,join} from 'node:path';
import {pathToFileURL} from 'node:url';
import assert from 'node:assert/strict';
const modulePath=resolve(process.argv[2]);
const esmPath=join(dirname(modulePath),'tet_simulator.integration.mjs');
await copyFile(modulePath,esmPath);
const {default:createModule}=await import(pathToFileURL(esmPath));
const module=await createModule({wasmBinary:await readFile(join(dirname(modulePath),'tet_simulator.wasm'))});
const hex=(await readFile(process.argv[3])).toString('hex');
const scenario={seed:42,range:6,devices:[
  {name:'Referee',className:'referee',x:0,y:0},
  {name:'Ann',className:'player',x:1.5,y:0},
  {name:'Ben',className:'player',x:3,y:0},
  {name:'Cat',className:'player',x:4.5,y:0},
]};
const sim=new module.TetSimulator(hex,JSON.stringify(scenario));
try {
  const frame=()=>JSON.parse(sim.readFrame());
  sim.advanceTo(3000);
  for(const device of frame().devices) assert.equal(device.status,'Loaded',device.problem);
  sim.command('start');
  sim.advanceTo(4000);
  for(let i=1;i<4;i++) assert.equal(sim.dispatch(i,'claim'),true);
  sim.advanceTo(20000);
  assert.equal(sim.dispatch(0,'call'),true);
  sim.advanceTo(40000);
  assert.equal(frame().devices[0].shown,'rounds=1');
  // The call pushes the rounds before it (atomic events), so the first round carries 0.
  for(let i=1;i<4;i++) assert.equal(frame().devices[i].shown,'heard=1 last=0');
  for(const device of frame().devices) assert.equal(device.error,null,device.problem);
  console.log('Real full-root archived histories and notification reactions passed in Wasm');
} finally {sim.delete();}
if(process.argv[4]) {
  const starter=(await readFile(process.argv[4])).toString('hex');
  const scenario={seed:7,range:35,devices:[
    {name:'Root',className:'',x:0,y:0},
    {name:'Red player',className:'player',x:15,y:0},
    {name:'Blue player',className:'player',x:25,y:15},
  ]};
  const sim=new module.TetSimulator(starter,JSON.stringify(scenario));
  try {
    const frame=()=>JSON.parse(sim.readFrame());
    sim.advanceTo(3000);
    assert.equal(frame().devices[0].status,'Loaded');
    assert.equal(frame().devices[0].shown,null);
    for(let i=1;i<3;i++) assert.equal(frame().devices[i].status,'Loaded');
    sim.command('start');
    sim.advanceTo(4500);
    assert.equal(sim.dispatch(1,'discover'),true);
    sim.advanceTo(5500);
    assert.equal(sim.dispatch(2,'discover'),true);
    for(let i=1;i<3;i++) assert.match(frame().devices[i].shown,/Discoveries: 1/);
    console.log('Control-only root and real Studio starter package passed in Wasm');
  } finally {sim.delete();}
}
