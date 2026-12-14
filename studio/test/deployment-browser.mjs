// Real panel + real shared C++ RootProxy Wasm, with only the serial byte device faked.
import { openStarter } from "./starter.mjs";
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
// The format version the root says, this Tet's (docs/storage.md#format-version).
const format = (await readFile(new URL('../../include/bricks/tet/format.hpp', import.meta.url), 'utf8')).match(/format_version = (\d+);/)[1];
const {chromium} = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');
const browser = await chromium.launch({headless:true, executablePath:process.env.CHROMIUM_PATH});
const context = await browser.newContext({viewport:{width:1440,height:1000}});
const page = await context.newPage();
const errors=[];page.on('pageerror',e=>errors.push(e.message));
await page.addInitScript(format=>{
  const state={commands:[],chooserGestures:[],opens:[],closed:0,garble:false,bytes:[],putIds:[]};
  window.serialFixture=state;
  Object.defineProperty(navigator,'serial',{value:{requestPort:async()=>{
    state.chooserGestures.push(navigator.userActivation.isActive);
    let input;
    const reply=text=>{
      // Fragment CRLF and protocol lines as a real byte stream does.
      const bytes=new TextEncoder().encode(text);
      for(let i=0;i<bytes.length;i+=7)input.enqueue(bytes.slice(i,i+7));
    };
    return {
      open:async options=>{state.opens.push(options);},
      close:async()=>{state.closed++;},
      readable:new ReadableStream({start(controller){input=controller;}}),
      writable:new WritableStream({async write(bytes){
        const command=new TextDecoder().decode(bytes).trimEnd();state.commands.push(command);
        if(command==='status')reply('I (42) root: serial monitor log\r\nTET STATUS root=1 format='+format+' mac=020000000001 session=0 setup=0 game=0 seq=0 running=0 started=0 error=none\r\n');
        else if(command.startsWith('sync'))reply(`TET ERROR ${command}: unknown command\n`);
        else if(command.startsWith('games '))reply(state.garble?'TET NOISE\n':'TET OK games 1 0 0\n');
        else if(command.startsWith('data ')){
          const hex=command.slice(5);for(let i=0;i<hex.length;i+=2)state.bytes.push(parseInt(hex.slice(i,i+2),16));
          reply('TET OK data '+state.bytes.length.toString(16)+'\n');
        }else if(command==='put'){
          const hash=new Uint8Array(await crypto.subtle.digest('SHA-256',new Uint8Array(state.bytes)));
          const id=Array.from(hash.slice(0,8),b=>b.toString(16).padStart(2,'0')).join('');state.putIds.push(id);reply('TET OK put '+id+'\n');
        }else if(command==='drop'){state.bytes=[];reply('TET OK drop 0\n');
        }else if(command.startsWith('has '))reply('TET OK has 1\n');
        else throw Error('Unexpected console command '+command);
      }}),
    };
  }}});
}, format);
try {
  await page.goto(new URL("?open=editor", process.env.STUDIO_URL || 'http://127.0.0.1:5190').href);
  await openStarter(page);
  await page.locator('#deployment-panel > summary').click();
  await page.locator('#connect-serial').click();
  await page.waitForFunction(()=>document.querySelector('.deployment-details').textContent.includes('installedGames'));
  assert.deepEqual(await page.evaluate(()=>serialFixture.chooserGestures),[true]);
  assert.deepEqual(await page.evaluate(()=>serialFixture.opens),[{baudRate:115200,flowControl:'none',bufferSize:8192}]);
  assert.match(await page.locator('#root-status').innerText(),/Root 020000000001.*paused.*none/);
  assert.match(await page.locator('.deployment-logs').textContent(),/serial monitor log/);
  assert.ok((await page.evaluate(()=>serialFixture.commands)).includes('games 0000000000000000 -'));
  const before=await page.evaluate(()=>serialFixture.commands.length);
  await page.locator('#refresh-root').click();
  await page.waitForFunction(count=>serialFixture.commands.length>count+2,before);
  console.log('Actual Wasm serial connection, chooser gesture, logs and catalog refresh passed');

  await page.locator('#build').click();
  await page.waitForFunction(()=>document.querySelector('#diagnostics').textContent.includes('Ready to simulate or export.') || (!document.querySelector('#build').disabled && !document.querySelector('#diagnostics').textContent.startsWith('Press ▶')),{}, {timeout:120000});
  assert.match(await page.locator('#diagnostics').innerText(),/^package \d+ of 65536 bytes/m);
  await page.waitForFunction(()=>!document.querySelector('#install-root').disabled);
  await page.locator('#install-root').click();
  await page.waitForFunction(()=>document.querySelector('#root-status').textContent.startsWith('Installed package '),{}, {timeout:30000});
  const transfer=await page.evaluate(()=>({commands:serialFixture.commands,ids:serialFixture.putIds,size:serialFixture.bytes.length}));
  assert.equal(transfer.ids.length,1);assert.ok(transfer.size>128);assert.ok(transfer.commands.filter(x=>x.startsWith('data ')).length>1);
  assert.ok(transfer.commands.includes('has '+transfer.ids[0]));
  assert.match(await page.locator('#root-status').innerText(),new RegExp(transfer.ids[0]));
  console.log('Current browser-built package installed via actual RootProxy byte transfer and SHA-256 verification');

  await page.locator('#disconnect-root').click();
  await page.waitForFunction(()=>document.querySelector('#root-status').textContent==='Disconnected');
  assert.equal(await page.evaluate(()=>serialFixture.closed),1);
  await page.evaluate(()=>{serialFixture.garble=true;});
  await page.locator('#connect-serial').click();
  await page.waitForFunction(()=>document.querySelector('#root-status').textContent.includes('Connection quarantined'));
  assert.equal(await page.locator('#refresh-root').isDisabled(),true);
  assert.equal(await page.locator('#install-root').isDisabled(),true);
  const quarantined=await page.evaluate(()=>serialFixture.commands.length);
  await page.waitForTimeout(5500);
  assert.equal(await page.evaluate(()=>serialFixture.commands.length),quarantined);
  await page.locator('#disconnect-root').click();
  await page.waitForFunction(()=>serialFixture.closed===2);
  assert.deepEqual(errors,[]);
  console.log('A garbled reply quarantined without polling or command replay; disconnect released serial');
} finally {await browser.close();}
