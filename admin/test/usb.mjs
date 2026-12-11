// The offline page's way to a root (offline/usb.js), in Node with fake ports: which port is used, and what becomes of one that fails.
//   node admin/test/usb.mjs <a Wasm build>/static
import assert from 'node:assert/strict';
import { pathToFileURL } from 'node:url';
import { resolve } from 'node:path';
const status = mac => `TET STATUS root=1 mac=${mac} session=0000000000000005 run=0000000000000003 seq=3 running=1 error=none\n`;
class Port {
  commands = []; opens = 0; lose = ''; hang = false; stuck = false;
  constructor(mac, vendor = 0x303a) { this.mac = mac; this.vendor = vendor; }
  getInfo() { return { usbVendorId: this.vendor }; }
  async open() {
    ++this.opens;
    if (this.refuse) throw new Error('Failed to open serial port');
    if (this.readable?.locked || this.writable?.locked) throw new Error('already open');
    if (this.hang) await new Promise(done => { this.allow = done; });
    this.readable = new ReadableStream({ start: c => { this.pull = () => c.error(new Error('gone')); this.say = text => c.enqueue(new TextEncoder().encode(text)); } });
    this.writable = new WritableStream({ write: async bytes => {
      const command = new TextDecoder().decode(bytes).trim(), [verb] = command.split(' ');
      this.commands.push(command);
      if (verb === this.lose) { this.lose = ''; if (this.stuck) await new Promise(() => {}); return; }
      if (this.mac) this.say(verb === 'status' ? status(this.mac) : verb.startsWith('sync') ? `TET ERROR ${verb}: unknown command\n` : `TET OK ${verb} 1\n`);
    } });
  }
  async close() { if (this.readable.locked || this.writable.locked) throw new Error('locked'); }
}
let A, B, ports = [], picked = null;
const serial = Object.assign(new EventTarget(), { getPorts: async () => ports, requestPort: async () => picked });
Object.defineProperty(globalThis, 'navigator', { value: { serial, userAgent: '' } });
globalThis.isSecureContext = true;
let turn = 0;
const start = async () => { A = new Port('aaaaaaaaaaaa'); B = new Port('bbbbbbbbbbbb'); return import(pathToFileURL(resolve(process.argv[2], 'usb.js')) + '?' + ++turn); };
const guard = 'mac=aaaaaaaaaaaa&session=0000000000000005&run=0000000000000003&seq=3&running=1';
const ask = async (page, body, ms = 20000) => (await page.request('', { body, signal: AbortSignal.timeout(ms) })).json();

// Only boards that may be roots are opened.
let page = await start();
const other = new Port('', 0x2341);
ports = [other, A];
assert.equal((await ask(page, 'op=status')).observed.mac, A.mac);
assert.equal(other.opens, 0);

// An answer that got lost: the same root is asked again, over the same opening, and nothing is sent twice.
page = await start(); ports = [A, B];
await ask(page, 'op=status');
A.lose = 'pause'; A.commands = [];
assert.equal((await ask(page, 'op=pause&' + guard)).uncertain, true);
assert.equal((await ask(page, 'op=status')).observed.mac, A.mac);
assert.equal((await ask(page, 'op=status')).observed.mac, A.mac);
assert.deepEqual([A.opens, B.opens, A.commands.filter(c => c === 'pause').length], [1, 0, 1]);
// Nor is another turned to at once as its cable comes loose.
ports = [B]; A.pull();
assert.equal((await ask(page, 'op=status')).uncertain, true);
ports = [A, B];
assert.equal((await ask(page, 'op=status')).observed.mac, A.mac);
assert.equal(B.opens, 0);

// A write that never ends does not keep the port from being opened again.
A.lose = 'pause'; A.stuck = true;
assert.equal((await ask(page, 'op=pause&' + guard)).uncertain, true);
A.stuck = false;
let observed = (await ask(page, 'op=status')).observed;
assert.equal(observed?.mac, A.mac);

// An opening that waits, as for the person's word: every request ends, one given up on before its turn is never sent, and the browser is asked once.
page = await start(); ports = [A];
A.hang = true; A.commands = [];
const began = Date.now(), first = ask(page, 'op=status', 2000), queued = ask(page, 'op=pause&' + guard, 2500);
await assert.rejects(first); await assert.rejects(queued);
assert.ok(Date.now() - began < 4000);
A.hang = false; A.allow();
assert.equal((await ask(page, 'op=status')).observed.mac, A.mac);
assert.equal(A.opens, 1);
assert.ok(!A.commands.includes('pause'));

// One that another page has says so; one chosen meanwhile is used.
page = await start(); ports = [A, B];
A.refuse = true;
assert.equal((await ask(page, 'op=status')).uncertain, true);
assert.equal(page.taken(), true);
picked = A; A.refuse = false;
assert.equal(await page.choose(), true);
assert.equal((await ask(page, 'op=status')).observed.mac, A.mac);
assert.equal(page.taken(), false);
console.log('USB: which port, lost answers, hung openings and writes, and a port taken passed');
process.exit();
