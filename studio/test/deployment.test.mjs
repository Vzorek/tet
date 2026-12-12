import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { createHash } from 'node:crypto';
import ts from 'typescript';
const link = new URL('../../admin/offline/root-link.js', import.meta.url).href;
const source = (await readFile(new URL('../src/deployment.ts', import.meta.url), 'utf8')).replace('../../admin/offline/root-link.js', link);
const {rootOver} = await import(link);
const js = ts.transpileModule(source, {compilerOptions: {target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.ES2022}}).outputText;
const {DeploymentController, ProxyTransport} = await import('data:text/javascript;base64,' + Buffer.from(js).toString('base64'));
// The format version the root says, this Tet's (docs/storage.md#format-version).
const format = (await readFile(new URL('../../include/bricks/tet/format.hpp', import.meta.url), 'utf8')).match(/format_version = (\d+);/)[1];
const observed = {mac:'aabbccddeeff',session:'00000000',setup:'0000',game:'0000000000000000',seq:'0',running:'0',error:'none',loaded:false,started:false};
function port(reply) {
  let input; let written=''; const commands=[];
  return {commands, readable:new ReadableStream({start(c){input=c;}}), writable:new WritableStream({write(bytes){
    written += new TextDecoder().decode(bytes);
    if(written.endsWith('\n')) {const command=written.trimEnd(); written='';commands.push(command); const response=reply(command);
      if(response) for(const fragment of response.match(/[^]{1,7}/g)) input.enqueue(new TextEncoder().encode(fragment));}
  }}), close:async()=>{}, open:async()=>{}};
}
test('controller clears stale guards and quarantines unknown outcomes without retry',async()=>{
  const calls=[];const controller=new DeploymentController({close:async()=>{},execute:async form=>{calls.push(form); if(calls.length===1)return {status:200,body:{observed}};throw Error('lost reply');}});
  await controller.request('status');await assert.rejects(controller.request('install-package',new Uint8Array([1,2])));
  const f=new URLSearchParams(calls[1]);assert.equal(f.get('artifact'),'0102');for(const k of ['mac','session','running'])assert.equal(f.get(k),observed[k]);assert.equal(f.get('seq'),null);
  assert.equal(controller.observed,undefined);await assert.rejects(controller.request('status'));assert.equal(calls.length,2);
});
test('known stale guard can refresh; host adapter sends exact origin-relative contract',async()=>{
  const previous=globalThis.fetch; const calls=[];
  globalThis.fetch=async (url,options)=>{calls.push({url,options});return {status:calls.length===1?409:200,json:async()=> calls.length===1?{error:'Root changed',uncertain:false}:{observed}};};
  try {const c=new DeploymentController(new ProxyTransport());await assert.rejects(c.request('status'));assert.equal(c.uncertain,false);await c.request('status');assert.equal(calls[1].url,'/api/root');assert.equal(calls[1].options.headers['X-Bricks-Admin'],'1');} finally {globalThis.fetch=previous;}
});
test('real shared RootProxy Wasm verifies chunks, staging, object hash and presence without replay',async()=>{
  const {default:factory}=await import('../public/deployment-core/root.js');
  const artifact=(await readFile(new URL('../../test/fixtures/package-golden.hex',import.meta.url),'utf8')).trim();
  const expected=createHash('sha256').update(Buffer.from(artifact,'hex')).digest('hex').slice(0,16);
  for(const scenario of ['success','leftover','wrong-hash','missing-object']) {
    let staged=scenario==='leftover'?5:0;
    const p=port(command=>{
      if(command==='status')return `log coexistence\nTET STATUS root=1 format=${format} mac=aabbccddeeff session=0 setup=0 game=0 seq=0 running=0 started=0 error=none\r\n`;
      if(command.startsWith('sync'))return `TET ERROR ${command}: unknown command\n`; // The new connection's first.
      if(command==='drop')return 'TET ERROR drop: unknown command\n'; // An older root, which keeps what was left over.
      if(command.startsWith('data ')){staged+=(command.length-5)/2;return `TET OK data ${staged.toString(16)}\n`;}
      if(command==='put')return `TET OK put ${scenario==='wrong-hash'?'0000000000000001':expected}\n`;
      if(command.startsWith('has '))return `TET OK has ${scenario==='missing-object'?'0':'1'}\n`;
      throw Error(command);
    });
    const c=new DeploymentController(await rootOver(factory,async()=>p));await c.request('status');
    if(scenario!=='success'){await assert.rejects(c.request('install-package',Buffer.from(artifact,'hex')));assert.equal(c.uncertain,true);if(scenario==='leftover')assert.equal(p.commands.includes('put'),false);const count=p.commands.length;await assert.rejects(c.request('status'));assert.equal(p.commands.length,count);}
    else{const r=await c.request('install-package',Buffer.from(artifact,'hex'));assert.equal(r.object,expected);assert.ok(p.commands.filter(c=>c.startsWith('data ')).length>1);assert.ok(p.commands.includes('has '+expected));}
    await c.close();
  }
});
