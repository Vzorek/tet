// Puts a firmware on a device over Web Serial, for app.js; nothing of the page (docs/flasher.md).
import { ESPLoader, Transport } from './esptool.js';

/// What went wrong, as the name of the page's text about it.
export class Trouble extends Error {
  constructor(name, values = {}, cause) { super(name + (cause ? ': ' + (cause.message ?? cause) : '')); Object.assign(this, { name, values }); }
}
const within = (promise, ms) => Promise.race([promise, new Promise((_, reject) => setTimeout(() => reject(new Error('timed out')), ms))]);
const sleep = ms => new Promise(done => setTimeout(done, ms));
const tableAt = 0x8000, tableSize = 0xc00;

/// The partitions that a table names, one line for each; none if there is no table.
export function partitions(bytes) {
  const found = [], view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  for (let at = 0; at + 32 <= bytes.length && view.getUint16(at, true) === 0x50aa; at += 32) {
    const name = new TextDecoder().decode(bytes.subarray(at + 12, at + 28)).replace(/\0.*$/s, '');
    found.push([name, bytes[at + 2], bytes[at + 3], view.getUint32(at + 4, true), view.getUint32(at + 8, true)].join());
  }
  return found;
}
const megabytes = text => parseInt(text) / (text.endsWith('KB') ? 1024 : 1);
/// esptool-js's name of a chip that index.json calls esp32c3, esp32s3, esp32.
export const chipName = chip => chip.toUpperCase().replace(/^ESP32(?=.)/, 'ESP32-');
const hex = bytes => Array.from(new Uint8Array(bytes), byte => byte.toString(16).padStart(2, '0')).join('');

/// The parts of `build` with their bytes, from `get(path)`, each exactly as it was built: its size and SHA-256 as index.json says.
export async function download(build, get) {
  return Promise.all(build.parts.map(async part => {
    let data;
    try { data = new Uint8Array(await get(part.path)); } catch (error) { throw new Trouble('download', {}, error); }
    if (data.length !== part.size || hex(await crypto.subtle.digest('SHA-256', data)) !== part.sha256) throw new Trouble('damaged', {}, part.path);
    return { ...part, data };
  }));
}

/// Opens it as a console, restarts it if asked to, and gives the text it prints to `heard`, until that returns true or `signal` is aborted.
export async function listen(port, heard, { restart = false, signal } = {}) {
  await port.open({ baudRate: 115200, bufferSize: 65536 });
  const reader = port.readable.getReader(), decoder = new TextDecoder(), stop = () => reader.cancel().catch(() => {});
  signal?.addEventListener('abort', stop);
  try {
    if (restart) await reset(port);
    for (;;) {
      if (signal?.aborted) return false;
      const { value, done } = await reader.read();
      if (done) return false;
      if (heard(decoder.decode(value, { stream: true }))) return true;
    }
  } finally {
    signal?.removeEventListener('abort', stop);
    reader.releaseLock();
    await within(port.close(), 2000).catch(() => {});
  }
}
export async function reset(port) {
  await port.setSignals({ dataTerminalReady: false, requestToSend: true });
  await sleep(100);
  await port.setSignals({ dataTerminalReady: false, requestToSend: false });
}

/// Installs `build`, one device's firmware of index.json, on the device at `port`, whose chip must be the build's. `get(path)` gives a part's
/// bytes. `wipe`: erase all it holds. `show(step, part)` tells how far it is, `log` every detail; `ask(question, values)` is the person's
/// answer. Gives the device's `mac`, `kind` and whether it `started`; null if the person said no.
export async function install(port, build, { wipe, speed, show, log, ask, seen, get }) {
  const transport = new Transport(port);
  transport.trace = () => {};
  // Over the chip's own USB there is no speed to choose, and changing it opens the port anew.
  const { usbVendorId, usbProductId } = port.getInfo(), own = usbVendorId === 0x303a && usbProductId === 0x1001;
  const loader = new ESPLoader({ transport, baudrate: own ? 115200 : speed, romBaudrate: 115200, terminal: { clean() {}, write: text => log(text.trim()), writeLine: log } });
  let began = false, result;
  try {
    show('connecting');
    try { await loader.main(); } catch (error) {
      throw new Trouble(/open|InvalidState/i.test(error.name + error.message) && !port.readable ? 'taken' : 'noConnect', {}, error);
    }
    const chip = loader.chip.CHIP_NAME, it = build;
    if (chip !== chipName(it.chip)) throw new Trouble('wrongChip', { chip, kind: it.device, needs: chipName(it.chip) });
    const mac = (await loader.chip.readMac(loader)).toLowerCase(), has = await loader.detectFlashSize();
    if (!has) throw new Trouble('noFlash');
    if (megabytes(has) < megabytes(it.flash.size)) throw new Trouble('smallFlash', { kind: it.device, has, needs: it.flash.size });
    if (it.psram && !(await loader.chip.getChipFeatures(loader)).some(f => /PSRAM 8MB/.test(f))) throw new Trouble('noPsram', { kind: it.device });
    show('recognized', it.device);
    if (seen.has(mac) && !await ask('askAgain')) return null;

    // All of it is here, and checked, before anything is erased.
    const files = await download(it, get);
    const there = partitions(await loader.readFlash(tableAt, tableSize)), wanted = partitions(files.find(f => f.offset === tableAt)?.data ?? new Uint8Array());
    log(`Partitions on the device: ${there.join(' ') || 'none'}`);
    if (!wipe && there.join() !== wanted.join()) {
      // Without any there is nothing to lose that could still be found.
      if (there.length && !await ask(there.some(p => p.startsWith('tet_')) ? 'askLayout' : 'askOther')) return null;
      wipe = true;
    }
    began = true;
    if (wipe) { show('erasing'); await loader.eraseFlash(); }
    const all = files.reduce((sum, f) => sum + f.size, 0);
    let before = 0;
    for (const file of files) {
      await loader.writeFlash({
        fileArray: [{ data: file.data, address: file.offset }], flashMode: 'keep', flashFreq: 'keep', flashSize: 'keep', eraseAll: false, compress: true,
        reportProgress: (_, written, total) => show('writing', (before + file.size * written / total) / all), calculateMD5Hash: () => file.md5,
      });
      before += file.size;
    }
    result = { mac, kind: it.device, started: false };
  } catch (error) {
    log(String(error.stack ?? error));
    throw error instanceof Trouble ? error : new Trouble(/MD5/.test(error.message) ? 'notSame' : began ? 'broke' : 'noConnect', {}, error);
  } finally {
    // One that got nothing goes on as it was.
    if (!result && port.readable) await within(reset(port), 1000).catch(() => {});
    await within(transport.disconnect(), 3000).catch(() => {});
  }
  show('starting');
  let heard = '';
  const patience = AbortSignal.timeout(15000);
  result.started = await listen(port, text => { log(text, true); return /TET READY /.test(heard = (heard + text).slice(-4000)); }, { restart: true, signal: patience }).catch(error => { log(String(error)); return false; });
  return result;
}
