// The flasher's page (docs/flasher.md): flash.js does the work.
import { install, listen, reset, Trouble } from './flash.js';
import { texts } from './texts.js';

const $ = id => document.getElementById(id), { serial } = navigator, preset = new URLSearchParams(location.search);
const svg = path => `<svg viewBox="0 0 24 24" aria-hidden="true"><path d="${path}"/></svg>`;
const icons = {
  plug: svg('M9 3v5M15 3v5M6 8h12v3a6 6 0 01-12 0zM12 17v4'), tick: svg('M5 13l4 4L19 7'), alert: svg('M12 4l9 16H3zM12 10v4M12 17v.1'), write: svg('M12 4v12M7 11l5 5 5-5M4 20h16'),
  play: svg('M7 4l13 8-13 8z'), stop: svg('M6 6h12v12H6z'), restart: svg('M4 12a8 8 0 108-8H6M10 8L6 4l4-4'), copy: svg('M9 9h11v11H9zM15 9V4H4v11h5'), bin: svg('M4 7h16M9 7V4h6v3M6 7l1 13h10l1-13'), send: svg('M4 12h15M13 6l6 6-6 6'),
  kept: svg('M7 19h10a4 4 0 000-8 6 6 0 00-11.500-1A4.500 4.500 0 007 19zM9 14l2 2 4-4'), notKept: svg('M7 19h10a4 4 0 000-8 6 6 0 00-11.500-1A4.500 4.500 0 007 19zM4 4l16 16'),
  sun: svg('M12 8a4 4 0 100 8 4 4 0 000-8M12 2v2M12 20v2M2 12h2M20 12h2M5 5l1.4 1.4M17.6 17.6L19 19M5 19l1.4-1.4M17.6 6.4L19 5'), moon: svg('M20 14A8 8 0 1110 4a7 7 0 0010 10z'), half: svg('M12 3a9 9 0 100 18 9 9 0 000-18M12 3v18M12 7h7M12 11h9M12 15h8'),
};
const stored = { get: key => { try { return localStorage.getItem(key); } catch { return null; } }, set: (key, value) => { try { if (value) localStorage.setItem(key, value); else localStorage.removeItem(key); } catch { /* not kept */ } } };
let language = [preset.get('lang'), stored.get('bricks-language'), ...navigator.languages.map(l => l.slice(0, 2)), 'en'].find(l => Object.hasOwn(texts, l));
/// A text; a pair of them with `part` 0 or 1.
function t(name, values = {}, part) {
  const text = texts[language][name];
  return (part === undefined ? text : text[part]).replace(/\{(\w+)\}/g, (_, key) => key === 'kind' ? texts[language][values.kind] ?? values.kind : values[key]);
}

// What the page shows.
let shown = ['idle', {}, ''], button = 'first', versions = [], busy = false, answer = null, keptOffline = false;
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
  $('go').hidden = busy || look === 'ask'; $('go').textContent = t(button); $('go').disabled = !versions.length || !!lack;
  for (const id of ['version', 'wipe', 'speed']) $(id).disabled = busy || look === 'ask';
  for (const id of ['console', 'reset']) $(id).disabled = busy;
  document.title = (writes ? `${values.percent} % · ` : look === 'done' ? '✓ ' : look === 'bad' || look === 'ask' ? '! ' : '') + t('title');
}
function ask(question, yes, values) {
  const before = shown;
  $('yes').textContent = t(yes); $('yes').dataset.t = yes; $('yes').className = yes === 'yesAgain' ? '' : 'danger';
  show(question, values, 'ask');
  $(yes === 'yesAgain' ? 'yes' : 'no').focus();
  return new Promise(resolve => { answer = resolve; }).then(is => { answer = null; show(...before); return is; });
}
$('yes').onclick = () => answer?.(true);
$('no').onclick = () => answer?.(false);

const themes = { '': ['half', 'themeAuto'], light: ['sun', 'themeLight'], dark: ['moon', 'themeDark'] }, dark = matchMedia('(prefers-color-scheme:dark)');
function label(id, icon, name) { $(id).innerHTML = icons[icon]; $(id).dataset.title = name; }
function build() { return versions[+$('version').value || 0]; }
function showVersion() {
  const it = build();
  $('version').hidden = versions.length < 2;
  $('version').replaceChildren(...versions.map((v, i) => Object.assign(document.createElement('option'), { value: i, textContent: nameOf(v), selected: v === it })));
  $('version-text').textContent = it && versions.length < 2 ? nameOf(it) : '';
  $('power').textContent = it ? t(it.power) : ''; $('power').className = it?.power ?? ''; $('power').title = it ? t(it.power + 'Title') : '';
}
const nameOf = v => `${t('version')} ${v.version} · ${new Date(v.date).toLocaleDateString(language, { dateStyle: 'medium' })} · ${v.commit}` + (versions.length > 1 ? ` · ${t(v.power)}` : '');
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
  for (const item of document.querySelectorAll('[data-kind]')) item.textContent = t(item.dataset.kind);
  showVersion(); show(...shown);
}
$('language').onclick = () => { language = language === 'en' ? 'cs' : 'en'; stored.set('bricks-language', language); translate(); };
$('theme').onclick = () => { const all = Object.keys(themes); stored.set('bricks-theme', all[(all.indexOf(stored.get('bricks-theme') ?? '') + 1) % all.length]); translate(); };
dark.onchange = translate;
$('kept').onclick = () => log(t($('kept').dataset.title));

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
  kindText.textContent = t(kind); kindText.dataset.kind = kind;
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
  log(`--- ${new Date().toLocaleTimeString()} ${nameOf(build())}`);
  try {
    lock = await navigator.wakeLock?.request('screen').catch(() => null);
    const result = await install(port, build(), {
      wipe: $('wipe').checked, speed: +$('speed').value, seen, log,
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
try {
  versions = await (await fetch('./firmware/versions.json')).json();
  showVersion();
  $('version').value = Math.max(0, versions.findIndex(v => [v.version, v.commit].includes(preset.get('version'))));
  $('version').onchange = showVersion;
  translate();
  if (!lack) $('go').focus();
  if (preset.get('erase') === '1' && !lack) $('wipe').click();
} catch (error) { log(String(error)); if (!lack) show('noFirmware', {}, 'bad'); }
async function showKept() { keptOffline = !!(await navigator.serviceWorker?.getRegistration())?.active; translate(); }
navigator.serviceWorker?.register('./sw.js', { updateViaCache: 'none' }).catch(error => log(String(error)));
navigator.serviceWorker?.ready.then(showKept);
showKept();
document.body.dataset.ready = '';
