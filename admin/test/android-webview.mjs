// Forward the debug WebView socket to localhost first; see admin/android/README.md.
import assert from 'node:assert/strict';
import {writeFile} from 'node:fs/promises';
const endpoint = process.env.WEBVIEW_CDP || 'http://127.0.0.1:9223';
const targets = await (await fetch(endpoint + '/json')).json();
const target = targets.find(t => t.type === 'page' && t.url.startsWith('http://127.0.0.1:8787/'));
assert.ok(target, 'Start the organizer activity and forward its debug WebView socket');
const socket = new WebSocket(target.webSocketDebuggerUrl);
await new Promise((resolve, reject) => { socket.onopen = resolve; socket.onerror = reject; });
let next = 0;
const pending = new Map();
socket.onmessage = event => {
  const message = JSON.parse(event.data), waiter = pending.get(message.id);
  if (!waiter) return;
  pending.delete(message.id);
  clearTimeout(waiter.timer);
  if (message.error) waiter.reject(new Error(JSON.stringify(message.error))); else waiter.resolve(message.result);
};
function call(method, params = {}) {
  return new Promise((resolve, reject) => {
    const id = ++next;
    const timer = setTimeout(() => { pending.delete(id); reject(new Error('CDP timeout: '+method)); }, 15000);
    pending.set(id, {resolve, reject, timer});
    socket.send(JSON.stringify({id, method, params}));
  });
}
async function evaluate(expression) {
  const result = await call('Runtime.evaluate', {expression, returnByValue:true, awaitPromise:true});
  if (result.exceptionDetails) throw new Error(JSON.stringify(result.exceptionDetails));
  return result.result.value;
}
async function notice(text) {
  for (let i=0; i<150; i++) {
    try { if (await evaluate(`document.getElementById('notice')?.textContent === ${JSON.stringify(text)}`)) return; } catch {}
    await new Promise(resolve => setTimeout(resolve, 100));
  }
  throw new Error('Expected '+text+', got '+await evaluate("document.getElementById('notice')?.textContent"));
}
async function ready() {
  for (let i=0; i<150; i++) {
    try { if (await evaluate("'ready' in document.body.dataset")) return; } catch {}
    await new Promise(resolve => setTimeout(resolve, 100));
  }
  throw new Error('The page did not open its workspace');
}
try {
  await call('Page.enable');
  for (const mode of ['service','browser']) {
    await call('Page.navigate', {url:'http://127.0.0.1:8787/?mode='+mode});
    await ready();
    const name = 'WebView '+mode;
    await evaluate(`(() => {
      document.getElementById('new-setup').click();
      const f = document.getElementById('setup-form');
      f.elements.name.value = ${JSON.stringify(name)};
      f.elements.game.value = 'demo';
      f.elements.assignments.value = '020000000001';
      f.dispatchEvent(new Event('input', {bubbles:true})); f.requestSubmit();
    })()`);
    await notice('Saved.');
    await call('Page.reload'); await ready();
    assert.ok((await evaluate("document.getElementById('setup-list').textContent")).includes(name));
    console.log('Android WebView '+mode+': saved and reloaded through real host');
  }
  const capture = await call('Page.captureScreenshot', {format:'png'});
  await writeFile('/tmp/bricks-organizer-webview.png', Buffer.from(capture.data, 'base64'));
} finally { socket.close(); }
