import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { createHash } from 'node:crypto';
import ts from 'typescript';
const source = await readFile(new URL('../src/deployment.ts', import.meta.url), 'utf8');
const js = ts.transpileModule(source, {compilerOptions: {target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.ES2022}}).outputText;
const {SerialLines, DeploymentController, ProxyTransport} = await import('data:text/javascript;base64,' + Buffer.from(js).toString('base64'));
const observed = {mac:'aabbccddeeff',session:'0000000000000000',run:'0000000000000000',seq:'0',running:'0',error:'none'};
function port(reply) {
  let input; let written=''; const commands=[];
  return {commands, readable:new ReadableStream({start(c){input=c;}}), writable:new WritableStream({write(bytes){
    written += new TextDecoder().decode(bytes);
    if(written.endsWith('\n')) {const command=written.trimEnd(); written='';commands.push(command); const response=reply(command);
      if(response) for(const fragment of response.match(/.{1,7}|\n/g)) input.enqueue(new TextEncoder().encode(fragment));}
  }}), close:async()=>{}, open:async()=>{}};
}
test('serial accepts fragmented CRLF and logs, rejects unexpected replies and deadline',async()=>{
  const logs=[];const p=port(()=> 'boot log\r\nTET STATUS root=1\r\n'); const lines=new SerialLines(p,l=>logs.push(l),100);
  assert.equal(await lines.exchange('status'),'TET STATUS root=1');assert.equal(logs[0],'boot log');await lines.close();
  for(const response of ['TET OK put 1\n', null]) {const l=new SerialLines(port(()=>response),()=>{},15);await assert.rejects(l.exchange('status'));await assert.rejects(l.exchange('status'));await l.close();}
});
test('serial deadline includes a blocked write even after an early reply',async()=>{
  let input, finishWrite;
  const p={readable:new ReadableStream({start(c){input=c;}}),writable:new WritableStream({write(){input.enqueue(new TextEncoder().encode('TET STATUS root=1\n'));return new Promise(resolve=>{finishWrite=resolve;});}}),close:async()=>{}};
  const lines=new SerialLines(p,()=>{},15);
  await assert.rejects(lines.exchange('status'),/timed out/);
  finishWrite();await lines.close();
});
test('controller clears stale guards and quarantines unknown outcomes without retry',async()=>{
  const calls=[];const controller=new DeploymentController({close:async()=>{},execute:async form=>{calls.push(form); if(calls.length===1)return {status:200,body:{observed}};throw Error('lost reply');}});
  await controller.request('status');await assert.rejects(controller.request('install-package',new Uint8Array([1,2])));
  const f=new URLSearchParams(calls[1]);assert.equal(f.get('artifact'),'0102');for(const k of ['mac','session','run','seq','running'])assert.equal(f.get(k),observed[k]);
  assert.equal(controller.observed,undefined);await assert.rejects(controller.request('status'));assert.equal(calls.length,2);
});
test('known stale guard can refresh; host adapter sends exact origin-relative contract',async()=>{
  const previous=globalThis.fetch; const calls=[];
  globalThis.fetch=async (url,options)=>{calls.push({url,options});return {status:calls.length===1?409:200,json:async()=> calls.length===1?{error:'Root changed',uncertain:false}:{observed}};};
  try {const c=new DeploymentController(new ProxyTransport());await assert.rejects(c.request('status'));assert.equal(c.uncertain,false);await c.request('status');assert.equal(calls[1].url,'/api/root');assert.equal(calls[1].options.headers['X-Bricks-Admin'],'1');} finally {globalThis.fetch=previous;}
});
test('real shared RootProxy Wasm verifies chunks, staging, object hash and presence without replay',async()=>{
  const {default:factory}=await import('../public/deployment-core/root.js');
  const artifact=(await readFile(new URL('../../tet/test/fixtures/package-v4-golden.hex',import.meta.url),'utf8')).trim();
  const expected=createHash('sha256').update(Buffer.from(artifact,'hex')).digest('hex').slice(0,16);
  for(const scenario of ['success','leftover','wrong-hash','missing-object']) {
    let staged=scenario==='leftover'?5:0;
    const p=port(command=>{
      if(command==='status')return 'log coexistence\nTET STATUS root=1 mac=aabbccddeeff session=0 run=0 seq=0 running=0 error=none\r\n';
      if(command.startsWith('data ')){staged+=(command.length-5)/2;return `TET OK data ${staged.toString(16)}\n`;}
      if(command==='put')return `TET OK put ${scenario==='wrong-hash'?'0000000000000001':expected}\n`;
      if(command.startsWith('has '))return `TET OK has ${scenario==='missing-object'?'0':'1'}\n`;
      throw Error(command);
    });
    const lines=new SerialLines(p,()=>{});const module=await factory({rootExchange:command=>lines.exchange(command)});
    const execute=async form=>JSON.parse(await module.ccall('deployment_execute','string',['string'],[form],{async:true}));
    const c=new DeploymentController({execute,close:()=>lines.close()});await c.request('status');
    if(scenario!=='success'){await assert.rejects(c.request('install-package',Buffer.from(artifact,'hex')));assert.equal(c.uncertain,true);if(scenario==='leftover')assert.equal(p.commands.includes('put'),false);const count=p.commands.length;await assert.rejects(c.request('status'));assert.equal(p.commands.length,count);}
    else{const r=await c.request('install-package',Buffer.from(artifact,'hex'));assert.equal(r.object,expected);assert.ok(p.commands.filter(c=>c.startsWith('data ')).length>1);assert.ok(p.commands.includes('has '+expected));}
    await c.close();
  }
});
