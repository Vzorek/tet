import { openStarter } from "./starter.mjs";
import { command } from "./menu.mjs";
import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
const {chromium}=await import(process.env.PLAYWRIGHT_MODULE||'playwright');
const browser=await chromium.launch({headless:true,executablePath:process.env.CHROMIUM_PATH});
const page=await browser.newPage({viewport:{width:1440,height:1000}}),errors=[];
page.on('pageerror',e=>errors.push(e.message));
try {
 await page.goto(new URL("?open=editor", process.env.STUDIO_URL||'http://127.0.0.1:5190').href);
 await openStarter(page);
 const download=page.waitForEvent('download');await command(page, "File", "Export project file");
 const project=JSON.parse(await readFile(await (await download).path(),'utf8'));
 project.name='Definition diagnostics test';
 // The build runs game.ts; the invalid amount is found while the definition runs, and its
 // position comes from the call's stack frame mapped back to game.ts, then to the argument.
 const source=project.files['game.ts'];assert.ok(source.includes('.add(1)'));
 const modified=source.replace('.add(1)','.add(-1)');project.files['game.ts']=modified;
 const before=modified.slice(0,modified.indexOf('.add(-1)')+'.add('.length).split('\n');
 const line=before.length,column=before.at(-1).length+1;assert.ok(line>1&&column>1);
 page.once('dialog',d=>d.accept());
 await page.locator('#import-project').setInputFiles({name:'definition-fault.json',mimeType:'application/json',buffer:Buffer.from(JSON.stringify(project))});
 await page.waitForFunction(()=>document.querySelector('#project-name').textContent==='Definition diagnostics test');
 await page.locator('#build').click();
 await page.waitForFunction(()=>/problem\(s\)|Ready to simulate|Error/.test(document.querySelector('#diagnostics').textContent),{},{timeout:120000});
 assert.doesNotMatch(await page.locator('#diagnostics').innerText(),/Ready to simulate/);
 const rows=await page.locator('#build-problems button').allInnerTexts();
 const located=rows.filter(r=>/must be a literal integer/.test(r));
 assert.equal(located.length,1,rows.join('\n'));
 assert.match(located[0],/^ERROR · (\S+) · GAME1003\s/);
 assert.equal(located[0].match(/^ERROR · (\S+) ·/)[1],`game.ts:${line}:${column}`);
 assert.match(located[0],/The update amount is -1, outside 0 through 4294967295: it must be a literal integer from 0 through 4294967295\./);
 assert.deepEqual(errors,[]);console.log(`Definition diagnostic located at game.ts:${line}:${column} in the browser compiler worker.`);
}catch(e){console.error(await page.locator('#diagnostics').innerText());console.error(await page.locator('#build-problems').innerText());throw e;}finally{await browser.close();}
