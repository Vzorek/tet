// The root at this computer's USB, for the page without a service (docs/platform-hosting.md#offline).
import createRoot from './root.js';
import { openSerial, rootOver } from './root-link.js';

/// The boards that are roots: Espressif's own USB, and the bridge that the ESP32-S3's console is behind.
const espressif = 0x303a, qinheng = 0x1a86, boards = [espressif, qinheng];

/// A root's console over WebUSB: the bulk pipes of its serial interface. Nothing that could reset the board is sent.
async function openUsb(device) {
  await device.open();
  try {
    if (!device.configuration) await device.selectConfiguration(1);
    const of = kind => device.configuration.interfaces.find(i => i.alternates[0].interfaceClass === kind);
    const data = of(10), ends = data.alternates[0].endpoints.filter(e => e.type === 'bulk');
    const [input, output] = ['in', 'out'].map(way => ends.find(e => e.direction === way));
    await device.claimInterface(data.interfaceNumber);
    if (device.vendorId === qinheng) {
      // A real serial line behind it, whose speed is to be set: 115200, 8 bits.
      const control = of(2).interfaceNumber;
      await device.claimInterface(control);
      await device.controlTransferOut({ requestType: 'class', recipient: 'interface', request: 0x20, value: 0, index: control }, new Uint8Array([0x00, 0xc2, 0x01, 0, 0, 0, 8]));
    }
    // A board drops what nobody takes for a while, such as while the page draws; so more is asked for than is yet read. Of one packet each, as
    // a longer one that happens to get whole packets only would wait for more.
    const take = () => { const taken = device.transferIn(input.endpointNumber, input.packetSize); taken.catch(() => {}); return taken; };
    const taking = Array.from({ length: 16 }, take);
    return {
      readable: new ReadableStream({ async pull(out) {
        for (;;) {
          const { data, status } = await taking.shift();
          taking.push(take());
          if (status !== 'ok') throw new Error(status);
          if (data.byteLength) { out.enqueue(new Uint8Array(data.buffer, data.byteOffset, data.byteLength)); return; }
        }
      } }, { highWaterMark: 0 }),
      writable: new WritableStream({ async write(bytes) { if ((await device.transferOut(output.endpointNumber, bytes)).status !== 'ok') throw new Error('Root write failed'); } }),
      close: () => device.close(),
    };
  } catch (error) { await device.close().catch(() => {}); throw error; }
}
const { serial, usb } = navigator;
const overSerial = serial && { from: serial, open: openSerial, all: () => serial.getPorts(), board: port => port.getInfo().usbVendorId,
  ask: () => serial.requestPort({ filters: boards.map(usbVendorId => ({ usbVendorId })) }) };
const overUsb = usb && { from: usb, open: openUsb, all: () => usb.getDevices(), board: device => device.vendorId,
  ask: () => usb.requestDevice({ filters: boards.map(vendorId => ({ vendorId })) }) };
/// Android's Web Serial is for Bluetooth, and for wired ports on few phones; elsewhere it is there, but finds none. Its browsers can say they are
/// on a desktop; but there is no WebHID.
const android = /Android/.test(navigator.userAgent) || (navigator.maxTouchPoints > 0 && !navigator.hid);
const way = android ? overUsb || overSerial : overSerial || overUsb;
/// What keeps this page from reaching any root.
export const lack = !isSecureContext ? 'secure' : !way ? 'usb' : '';
/// The ports that were allowed and may be roots: opening another could reset what it is, and it would be written to.
const ports = async () => (await way.all()).filter(port => boards.includes(way.board(port)));

/// The port to use and the one last opened; whether its root gave no status; since when it is gone; and whether it would not open.
let port = null, opened = null, failed = false, goneAt = 0, refused = false, root = null;
function use(it) { port = it; failed = false; goneAt = 0; }
async function open() {
  const all = await ports();
  if (port && !all.includes(port)) {
    goneAt ||= Date.now();
    // A cable that comes loose for a moment is not to bring in a spare root.
    if (Date.now() - goneAt < 10000) throw new Error('Unplugged');
  }
  if (!all.length) throw new Error('No root');
  if (failed || !all.includes(port)) use(all[(all.indexOf(port) + 1) % all.length]);
  opened = port; goneAt = 0; refused = false;
  return way.open(port).catch(error => { refused = true; throw error; });
}
/// Whether the root is there, but would not open: another page or program may have it.
export const taken = () => refused;
/// Makes sure there is a root to try, asking for one if need be, which takes a click; whether there is.
export async function choose() {
  if (lack) return false;
  const all = await ports();
  if (all.length && !failed && (!port || all.includes(port))) return true;
  try { use(await way.ask()); } catch { /* none was chosen */ }
  return (await ports()).length > 0;
}
/// Calls `act` as a root is plugged in or out.
export function watch(act) {
  way?.from.addEventListener('disconnect', act);
  way?.from.addEventListener('connect', async event => {
    const all = await ports(), it = event.device ?? event.target;
    // The one that was pulled out, though the browser may take it for another.
    if (!all.includes(port) && all.includes(it)) use(it);
    act();
  });
}

/// As `fetch` of the service's /api/root.
export async function request(_, { body, signal }) {
  const form = String(body);
  if (!/^op=inspect-package(&|$)/.test(form) && (lack || !(await ports()).length)) return { ok: false, json: async () => ({ error: 'No root console configured', uncertain: false }) };
  // Given up on, it still runs to its end, and the next one waits for that.
  const { status, body: answer } = await Promise.race([answered(form, signal), new Promise((_, reject) => signal?.addEventListener('abort', () => reject(signal.reason)))]);
  return { ok: status === 200, json: async () => answer };
}
async function answered(form, signal) {
  const mine = root ??= rootOver(createRoot, open, null, () => opened === port);
  try {
    const reply = await (await mine).execute(form, signal);
    // Any other request that fails is not yet a reason to turn to another root.
    if (/^op=status(&|$)/.test(form) && opened === port) failed = !!reply.body.uncertain && (await ports()).includes(port);
    return reply;
  } catch (error) {
    // Its file did not come, or it broke.
    if (!signal?.aborted && root === mine) { root = null; mine.then(it => it.close()).catch(() => {}); }
    throw error;
  }
}
