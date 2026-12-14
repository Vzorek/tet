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
 project.name='Runtime diagnostics test';
 project.files['player-generic.ts']=`import { defineAdapter } from "./authoring.js";
import type { player } from "./game.js";
// The build renders each class once (GAME1005); the failure comes from the second render on, in the simulation.
let renders = 0;
defineAdapter<typeof player>(game => ({
 on: { discover: () => game.events.discover() },
 render(_event, api) { if (++renders > 1) throw new Error("Deliberate render failure"); api.text(""); },
}));`;
 page.once('dialog',d=>d.accept());
 await page.locator('#import-project').setInputFiles({name:'runtime-fault.json',mimeType:'application/json',buffer:Buffer.from(JSON.stringify(project))});
 await page.waitForFunction(()=>document.querySelector('#project-name').textContent==='Runtime diagnostics test');
 await page.locator('#build').click();await page.waitForFunction(()=>document.querySelector('#diagnostics').textContent.includes('Ready to simulate or export.'),{},{timeout:120000});
 await page.locator('#trace-panel > summary').click();
 await page.locator('#run').click();await page.waitForFunction(()=>!document.querySelector('#trace').disabled);
 await page.getByRole('slider',{name:'Simulation time'}).fill('6000');await page.getByRole('slider',{name:'Simulation time'}).dispatchEvent('input');
 const problem=page.locator('#runtime-problems button').first();await problem.waitFor();
 assert.match(await problem.innerText(),/player/i);await problem.click();
 const output=await page.locator('#device-output').innerText();assert.match(output,/error/);assert.match(output,/player/i);
 assert.deepEqual(errors,[]);console.log('Real TET adapter failure surfaced as a selectable per-device runtime problem.');
}catch(e){console.error(await page.locator('#diagnostics').innerText());console.error(await page.locator('#device-output').innerText());throw e;}finally{await browser.close();}
