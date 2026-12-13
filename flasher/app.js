// The flasher's page (docs/flasher.md): flash.js does the work.
import { chipName, install, listen, reset, Trouble } from './flash.js';
import { texts } from './texts.js';

const $ = id => document.getElementById(id), { serial } = navigator, preset = new URLSearchParams(location.search);
const svg = path => `<svg viewBox="0 0 24 24" aria-hidden="true"><path d="${path}"/></svg>`;
const icons = {
  plug: svg('M9 3v5M15 3v5M6 8h12v3a6 6 0 01-12 0zM12 17v4'), tick: svg('M5 13l4 4L19 7'), alert: svg('M12 4l9 16H3zM12 10v4M12 17v.1'), write: svg('M12 4v12M7 11l5 5 5-5M4 20h16'),
  notices: svg('M6 3h9l4 4v14H6zM14 3v5h5M9 12h7M9 16h7'), app: svg('M2 12s4-7 10-7 10 7 10 7-4 7-10 7S2 12 2 12zM12 9a3 3 0 100 6 3 3 0 000-6'), play: svg('M7 4l13 8-13 8z'), stop: svg('M6 6h12v12H6z'), restart: svg('M4 12a8 8 0 108-8H6M10 8L6 4l4-4'), copy: svg('M9 9h11v11H9zM15 9V4H4v11h5'), bin: svg('M4 7h16M9 7V4h6v3M6 7l1 13h10l1-13'), send: svg('M4 12h15M13 6l6 6-6 6'),
  kept: svg('M7 19h10a4 4 0 000-8 6 6 0 00-11.500-1A4.500 4.500 0 007 19zM9 14l2 2 4-4'), notKept: svg('M7 19h10a4 4 0 000-8 6 6 0 00-11.500-1A4.500 4.500 0 007 19zM4 4l16 16'),
  sun: svg('M12 8a4 4 0 100 8 4 4 0 000-8M12 2v2M12 20v2M2 12h2M20 12h2M5 5l1.4 1.4M17.6 17.6L19 19M5 19l1.4-1.4M17.6 6.4L19 5'), moon: svg('M20 14A8 8 0 1110 4a7 7 0 0010 10z'), half: svg('M12 3a9 9 0 100 18 9 9 0 000-18M12 3v18M12 7h7M12 11h9M12 15h8'),
};
const stored = { get: key => { try { return localStorage.getItem(key); } catch { return null; } }, set: (key, value) => { try { if (value) localStorage.setItem(key, value); else localStorage.removeItem(key); } catch { /* not kept */ } } };
let language = [preset.get('lang'), stored.get('bricks-language'), ...navigator.languages.map(l => l.slice(0, 2)), 'en'].find(l => Object.hasOwn(texts, l));
/// A text; a pair of them with `part` 0 or 1.
function t(name, values = {}, part) {
  const text = texts[language][name];
  return (part === undefined ? text : text[part]).replace(/\{(\w+)\}/g, (_, key) => key === 'kind' ? deviceName(values.kind) : values[key]);
}

// The firmware: firmware/index.json beside the page, unless ?index= names another (docs/flasher.md). Paths in it are relative to it.
const indexUrl = new URL(preset.get('index') ?? 'firmware/index.json', location);
const store = 'tet-flasher-firmware';
/// A file of the firmware: the index anew each time, the rest, named by its hash, kept; what is kept serves when there is no network.
async function fetched(path, fresh = false) {
  const url = new URL(path, indexUrl).href, cache = await globalThis.caches?.open(store).catch(() => null);
  const kept = await cache?.match(url);
  if (kept && !fresh) return kept;
  try {
    const reply = await fetch(url, { cache: fresh ? 'no-cache' : 'default' });
    if (!reply.ok) throw new Error(`${reply.status} ${url}`);
    await cache?.put(url, reply.clone()).catch(() => {});
    return reply;
  } catch (error) { if (kept) return kept; throw error; }
}
const get = async path => (await fetched(path)).arrayBuffer();
/// The build of every device chosen by default is kept for when there is no network; what the index no longer has is dropped.
async function keep() {
  const cache = await globalThis.caches?.open(store).catch(() => null);
  if (!cache) return;
  const chosen = devices.map(device => builds.filter(b => b.device === device)).map(list => list[preferred(list)]);
  await Promise.all(chosen.flatMap(b => [...b.parts.map(p => p.path), ...b.photos.slice(0, 1)]).map(path => fetched(path).catch(error => log(String(error)))));
  const wanted = new Set([indexUrl.href, ...builds.flatMap(b => [...b.parts.map(p => p.path), ...b.photos, ...(b.notices ? [b.notices] : [])]).map(path => new URL(path, indexUrl).href)]);
  for (const request of await cache.keys()) if (!wanted.has(request.url)) await cache.delete(request);
}

// What the page shows.
let shown = ['idle', {}, ''], button = 'first', versions = [], busy = false, answer = null, keptOffline = false;
// Every build of index.json, newest first; the device types in them; the one chosen, and its builds.
let builds = [], devices = [], device = '';
const signs = { '': 'plug', busy: 'write', done: 'tick', bad: 'alert', ask: 'alert', odd: 'alert' };
/// `look`: busy, done, bad (it failed), odd (look at it), ask.
function show(name, values = {}, look = '') {
  const changed = shown[2] !== look || !$('sign').innerHTML;
  shown = [name, values, look];
  $('work').className = look;
  if (changed) $('sign').innerHTML = icons[signs[look]];
  for (const [id, part] of [['title', 0], ['words', 1]]) { const text = t(name, values, part); if ($(id).textContent !== text) $(id).textContent = text; }
  const writes = name === 'writing';
  $('bar').hidden = !writes; $('bar').firstChild.style.width = (values.percent ?? 0) + '%'; $('bar').setAttribute('aria-valuenow', values.percent ?? 0);
  $('asking').hidden = look !== 'ask';
  $('app').hidden = busy;
  $('go').hidden = busy || look === 'ask'; $('go').textContent = t(button); $('go').disabled = !versions.length || !!lack;
  for (const id of ['version', 'wipe', 'speed']) $(id).disabled = busy || look === 'ask';
  for (const item of $('devices').children) item.disabled = busy || look === 'ask';
  for (const id of ['console', 'reset']) $(id).disabled = busy;
  document.title = (writes ? `${values.percent} % · ` : look === 'done' ? '✓ ' : look === 'bad' || look === 'ask' ? '! ' : '') + t('title');
}
function ask(question, yes, values) {
  const before = shown;
  const harmless = ['yesAgain', 'yesApp'].includes(yes);
  $('yes').textContent = t(yes); $('yes').dataset.t = yes; $('yes').className = harmless ? '' : 'danger';
  show(question, values, 'ask');
  $(harmless ? 'yes' : 'no').focus();
  return new Promise(resolve => { answer = resolve; }).then(is => { answer = null; show(...before); return is; });
}
$('yes').onclick = () => answer?.(true);
$('no').onclick = () => answer?.(false);

const themes = { '': ['half', 'themeAuto'], light: ['sun', 'themeLight'], dark: ['moon', 'themeDark'] }, dark = matchMedia('(prefers-color-scheme:dark)');
function label(id, icon, name) { $(id).innerHTML = icons[icon]; $(id).dataset.title = name; }
function build() { return versions[+$('version').value || 0]; }
/// A device type's name, as its newest build says it.
function deviceName(id) { const name = builds.find(b => b.device === id)?.name; return name?.[language] ?? name?.en ?? id; }
/// A board, where a device type has no photo: its chip on it.
const board = chip => `<svg class="board" viewBox="0 0 120 90" aria-hidden="true"><rect x="8" y="14" width="104" height="62" rx="6"/><rect x="40" y="27" width="40" height="36" rx="3"/>`
  + `<path d="M22 14V6M34 14V6M46 14V6M58 14V6M70 14V6M82 14V6M94 14V6M22 76v8M34 76v8M46 76v8M58 76v8M70 76v8M82 76v8M94 76v8"/><circle cx="18" cy="66" r="3"/>`
  + `<text x="60" y="50">${chipName(chip).replace(/^ESP(32-)?/, '')}</text></svg>`;
/// The device types to choose from, each by its photo.
function showDevices() {
  $('devices').replaceChildren(...devices.map(id => {
    const it = builds.find(b => b.device === id), item = document.createElement('button');
    item.className = 'device'; item.type = 'button'; item.dataset.device = id;
    item.setAttribute('role', 'radio'); item.setAttribute('aria-checked', id === device);
    item.title = deviceName(id); item.setAttribute('aria-label', item.title);
    item.innerHTML = board(it.chip);
    if (it.photos.length) {
      const photo = Object.assign(document.createElement('img'), { alt: '', onload: () => item.replaceChildren(photo) });
      fetched(it.photos[0]).then(reply => reply.blob()).then(blob => { photo.src = URL.createObjectURL(blob); }).catch(() => {});
    }
    item.onclick = () => pick(id);
    return item;
  }));
  $('devices').hidden = !devices.length;
}
/// Of a device type's builds, newest first, the one offered first: the newest release (a build of a `v…` tag), else the newest.
function preferred(list) { return Math.max(0, list.findIndex(v => /^v\d/.test(v.branch))); }
/// A device type, and the build asked for, else its newest release, else its newest build.
function pick(id, version) {
  device = id; stored.set('tet-flasher-device', id);
  versions = builds.filter(b => b.device === id);
  const asked = version ? versions.findIndex(v => v.version === version || v.commit.startsWith(version)) : -1;
  const at = asked >= 0 ? asked : preferred(versions);
  $('version').replaceChildren(...versions.map((v, i) => Object.assign(document.createElement('option'), { value: i, selected: i === at })));
  translate();
}
function showVersion() {
  const it = build();
  for (const item of $('devices').children) item.setAttribute('aria-checked', item.dataset.device === device);
  $('device-name').textContent = device ? deviceName(device) : '';
  $('device-name').title = it?.description[language] ?? '';
  $('version').hidden = versions.length < 2;
  $('version').replaceChildren(...versions.map((v, i) => Object.assign(document.createElement('option'), { value: i, textContent: nameOf(v), selected: v === it })));
  $('version-text').textContent = it && versions.length < 2 ? nameOf(it) : '';
  $('chip').textContent = it ? chipName(it.chip) : ''; $('chip').title = t('chip');
  $('power').textContent = it ? t(it.power) : ''; $('power').className = it?.power ?? ''; $('power').title = it ? t(it.power + 'Title') : '';
  $('untested').hidden = it?.tested !== false; $('untested').textContent = t('untested'); $('untested').title = t('untestedTitle');
  $('notices').hidden = !it?.notices; if (it?.notices) $('notices').href = new URL(it.notices, indexUrl).href;
}
const nameOf = v => `${v.branch} · ${v.commit.slice(0, 7)} · ${new Date(v.date).toLocaleDateString(language, { dateStyle: 'medium' })} · ${v.version}` + (v.power === 'bench' ? ` · ${t('bench')}` : '');
/// Everything anew, in the language and colours chosen.
function translate() {
  const theme = stored.get('bricks-theme') ?? '';
  document.documentElement.lang = language;
  document.documentElement.dataset.theme = theme || (dark.matches ? 'dark' : 'light');
  label('theme', ...themes[theme]); label('kept', keptOffline ? 'kept' : 'notKept', keptOffline ? 'worksOffline' : 'notOffline'); $('kept').classList.toggle('not', !keptOffline);
  label('console', listening ? 'stop' : 'play', listening ? 'stopConsole' : 'startConsole');
  $('language').textContent = t('otherCode'); $('language').lang = language === 'en' ? 'cs' : 'en';
  for (const item of document.querySelectorAll('[data-t]')) item.textContent = t(item.dataset.t);
  for (const item of document.querySelectorAll('[data-title]')) { item.title = t(item.dataset.title); item.setAttribute('aria-label', item.title); }
  for (const item of document.querySelectorAll('[data-label]')) item.setAttribute('aria-label', t(item.dataset.label));
  $('command').placeholder = t('command');
  for (const item of document.querySelectorAll('[data-kind]')) item.textContent = deviceName(item.dataset.kind);
  for (const item of $('devices').children) { item.title = deviceName(item.dataset.device); item.setAttribute('aria-label', item.title); }
  showVersion(); show(...shown);
}
$('language').onclick = () => { language = language === 'en' ? 'cs' : 'en'; stored.set('bricks-language', language); translate(); };
$('theme').onclick = () => { const all = Object.keys(themes); stored.set('bricks-theme', all[(all.indexOf(stored.get('bricks-theme') ?? '') + 1) % all.length]); translate(); };
dark.onchange = translate;
$('kept').onclick = () => log(t($('kept').dataset.title));
// The app, beside it on the site (docs/flasher.md): asked first where leaving loses the list of devices done or the console; not while it writes.
$('app').onclick = async event => {
  if (event.ctrlKey || event.metaKey || event.shiftKey) return;
  event.preventDefault();
  if (busy || shown[2] === 'ask') return;
  if ((seen.size || listening) && !await ask('askApp', 'yesApp')) return;
  location.href = $('app').href;
};

// The log.
function log(text, part = false) {
  const lines = $('lines'), last = lines.scrollHeight - lines.scrollTop - lines.clientHeight < 30;
  lines.append((text + (part ? '' : '\n')).replace(/\x1b\[[0-9;]*m|\r/g, ''));
  while (lines.childNodes.length > 5000) lines.firstChild.remove();
  if (last) lines.scrollTop = lines.scrollHeight;
}
$('copy').onclick = () => navigator.clipboard.writeText($('lines').textContent).catch(error => log(String(error)));
$('clear').onclick = () => { $('lines').textContent = ''; };
$('log').open = preset.has('log');

// Devices.
let lastPort = null;
const seen = new Set();
const there = async () => (await serial.getPorts()).filter(port => port.connected !== false);
/// The device to use: the only one there, unless it is the one just done, else the one that the person chooses in the browser's list.
async function choose(fresh) {
  const all = await there();
  if (all.length === 1 && !(fresh && all[0] === lastPort)) return all[0];
  const before = shown;
  show('choosing');
  try { return await serial.requestPort(); } catch { return null; } finally { show(...before); }
}
/// A device is told by the end of its address.
function listDone(mac, kind, ms) {
  const item = document.createElement('li'), name = document.createElement('span'), time = document.createElement('small'), kindText = document.createElement('b');
  item.innerHTML = icons.tick;
  kindText.textContent = deviceName(kind); kindText.dataset.kind = kind;
  name.append(kindText, ' ' + mac.slice(-5)); time.textContent = `${new Date().toLocaleTimeString(language, { timeStyle: 'short' })} · ${Math.round(ms / 1000)} s`;
  item.append(name, time); $('done').querySelector('ol').prepend(item);
  $('done').hidden = false; $('count').textContent = seen.size;
}
$('go').onclick = async () => {
  if (busy) return;
  await stopConsole();
  const port = await choose(true);
  if (!port) { show('notChosen'); return; }
  const began = Date.now();
  let kind = '', lock = null;
  busy = true;
  log(`--- ${new Date().toLocaleTimeString()} ${build().device} ${nameOf(build())}`);
  try {
    lock = await navigator.wakeLock?.request('screen').catch(() => null);
    const result = await install(port, build(), {
      wipe: $('wipe').checked, speed: +$('speed').value, seen, log, get,
      show(step, part) { if (step === 'recognized') kind = part; show(step, { kind, percent: step === 'writing' ? Math.floor(part * 100) : 0 }, 'busy'); },
      ask: (question, values) => ask(question, question === 'askAgain' ? 'yesAgain' : 'yesErase', { kind, ...values }),
    });
    busy = false;
    lastPort = port; button = 'next';
    if (!result) { show('stopped'); return; }
    seen.add(result.mac);
    listDone(result.mac, result.kind, Date.now() - began);
    show(result.started ? 'done' : 'silent', { kind: result.kind }, result.started ? 'done' : 'odd');
  } catch (error) {
    busy = false; button = 'again';
    lastPort = port; // It may be the wrong one: the list is shown again.
    log(String(error.stack ?? error));
    const trouble = error instanceof Trouble ? error : new Trouble('broke');
    show(trouble.name, trouble.values, 'bad');
  } finally { lock?.release().catch(() => {}); if (!$('go').hidden) $('go').focus(); }
};
$('wipe').onchange = async () => { if ($('wipe').checked && !await ask('askWipe', 'yesWipe')) $('wipe').checked = false; $('wipe').focus(); };
serial?.addEventListener('disconnect', event => {
  if (event.target === lastPort) lastPort = null;
  if (!busy && ['', 'done', 'odd'].includes(shown[2])) show('idle');
});
addEventListener('beforeunload', event => { if (busy) event.preventDefault(); });

// The console.
let listening = null, consolePort = null, ended = Promise.resolve();
async function stopConsole() { listening?.abort(); await ended; }
async function startConsole(restart = false) {
  const port = await choose(false);
  if (!port) return;
  const mine = listening = new AbortController();
  consolePort = port; $('typing').hidden = false; $('log').open = true; translate();
  ended = listen(port, text => { log(text, true); }, { signal: mine.signal, restart }).catch(error => log(String(error))).then(() => {
    if (listening === mine) { listening = null; $('typing').hidden = true; translate(); }
  });
}
$('console').onclick = () => (listening ? stopConsole() : startConsole());
$('reset').onclick = () => (listening ? reset(consolePort).catch(error => log(String(error))) : startConsole(true));
$('typing').onsubmit = async event => {
  event.preventDefault();
  if (!consolePort?.writable) return;
  const writer = consolePort.writable.getWriter(), text = $('command').value;
  $('command').value = ''; log('> ' + text);
  try { await writer.write(new TextEncoder().encode(text + '\n')); } catch (error) { log(String(error)); } finally { writer.releaseLock(); }
};

// The start.
const lack = !isSecureContext ? 'notSecure' : !serial ? 'noSerial' : '';
for (const item of document.querySelectorAll('[data-icon]')) item.innerHTML = icons[item.dataset.icon];
if (['921600', '460800', '115200'].includes(preset.get('speed'))) $('speed').value = preset.get('speed');
if (lack) shown = [lack, {}, 'bad'];
translate();
$('version').onchange = showVersion;
try {
  const index = await (await fetched(indexUrl.href, true)).json();
  if (index.schema !== 1) throw new Error(`index.json of schema ${index.schema}, not 1`);
  builds = index.builds.toSorted((a, b) => b.date.localeCompare(a.date));
  devices = [...new Set(builds.map(b => b.device))].sort((a, b) => deviceName(a).localeCompare(deviceName(b)));
  if (!devices.length) throw new Error('index.json has no builds');
  showDevices();
  pick([preset.get('device'), stored.get('tet-flasher-device')].find(id => devices.includes(id)) ?? devices[0], preset.get('version'));
  if (!lack) $('go').focus();
  if (preset.get('erase') === '1' && !lack) $('wipe').click();
  keep().catch(error => log(String(error))).finally(() => { document.body.dataset.kept = ''; });
} catch (error) { log(String(error)); if (!lack) show('noFirmware', {}, 'bad'); }
async function showKept() { keptOffline = !!(await navigator.serviceWorker?.getRegistration())?.active; translate(); }
navigator.serviceWorker?.register('./sw.js', { updateViaCache: 'none' }).catch(error => log(String(error)));
navigator.serviceWorker?.ready.then(showKept);
showKept();
document.body.dataset.ready = '';
