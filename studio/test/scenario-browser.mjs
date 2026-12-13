import { openStarter } from "./starter.mjs";
import { command } from "./menu.mjs";
import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
const {chromium} = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');
const browser = await chromium.launch({headless:true,executablePath:process.env.CHROMIUM_PATH});
const page = await browser.newPage({viewport:{width:1600,height:1100}});
const panel=page.locator('#scenario-editor');
async function snapshot(){const d=page.waitForEvent('download');await command(page, "File", "Export project file");return JSON.parse(await readFile(await(await d).path(),'utf8'));}
async function scenario(){return JSON.parse((await snapshot()).files['scenario.json']);}
async function saved(){await panel.getByText('Scenario saved',{exact:true}).waitFor();}
async function change(input,value){await input.fill(value);await input.press('Tab');await saved();}
try{
 await page.goto(new URL("?open=editor", process.env.STUDIO_URL||'http://127.0.0.1:5187').href);
 await page.locator('#files').getByRole('treeitem',{name:'game.ts',exact:true}).waitFor();
 await openStarter(page);
 await page.locator('#scenario-panel summary').click();
 const initial=await scenario();
 await panel.getByRole('button',{name:'Add device',exact:true}).click();await saved();
 const row=panel.locator('fieldset').filter({has:page.locator('legend',{hasText:`Device ${initial.devices.length}`})}).last();
 await change(row.getByLabel('Name',{exact:true}),'Authored player');
 await change(row.getByLabel('Class (blank = unassigned)'),'player');
 await change(row.getByLabel('Setup values (JSON u32 map)'),'{"team":7}');
 await change(row.getByLabel('X',{exact:true}),'8');
 let authored=await scenario();assert.equal(authored.devices.at(-1).name,'Authored player');assert.deepEqual(authored.devices.at(-1).values,{team:7});
 const box=await panel.locator('.scenario-map circle').last().boundingBox();assert.ok(box);
 await page.mouse.move(box.x+box.width/2,box.y+box.height/2);await page.mouse.down();await page.mouse.move(box.x+25,box.y+12,{steps:4});await page.mouse.up();await saved();
 authored=await scenario();assert.notEqual(authored.devices.at(-1).x,8);
 await panel.getByRole('button',{name:'Add timed action',exact:true}).click();await saved();
 assert.equal((await scenario()).actions.length,(initial.actions?.length??0)+1);
 assert.equal(await panel.locator('fieldset').filter({has:page.locator('legend',{hasText:'0 · Root'})}).getByRole('button').isDisabled(),true);
 // Scenario saved means written to the project; the project reaches browser storage after a short debounce.
 await page.locator('#storage-status').getByText('Saved on this browser.',{exact:true}).waitFor();
 await page.reload();await page.locator('#files').getByRole('treeitem',{name:'game.ts',exact:true}).waitFor();assert.equal((await scenario()).devices.at(-1).name,'Authored player');
 console.log('Scenario browser authoring, map drag, export and reload passed');
}finally{await browser.close();}
