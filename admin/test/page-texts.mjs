// The pages' texts and colours (docs/admin-internals.md): the languages have the same keys, forms and fillings; nothing
// visible is written outside their tables; and the colours of text meet WCAG AA in the light and in the dark.
// Usage: node admin/test/page-texts.mjs
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
const { texts, t, translate, warnings } = await import('../web/live.js');
const read = name => readFileSync(new URL('../web/' + name, import.meta.url), 'utf8');
const html = read('index.html'), css = read('style.css');
const [code, tables] = read('live.js').split('export const texts');
const script = (read('app.js') + code + tables.slice(tables.indexOf('const languageKey'))).split('\n').filter(line => !/^\s*\/\//.test(line)).join('\n').replace(/ \/\/ .*$/gm, '');

// The same keys, with the same things filled in; every form a language's numbers need, and no other.
const fillings = text => [...new Set(text.match(/\{\w+\}/g))].sort().join();
for (const [language, table] of Object.entries(texts)) {
  assert.deepEqual(Object.keys(table).sort(), Object.keys(texts.en).sort(), language);
  const rules = new Intl.PluralRules(language), forms = [...new Set([1, 2, 5, 0, 21].map(n => rules.select(n)))].sort();
  for (const [key, text] of Object.entries(table)) {
    assert.equal(typeof text, typeof texts.en[key], key);
    if (typeof text === 'object') assert.deepEqual(Object.keys(text).sort(), forms, `${language} ${key}`);
    for (const form of typeof text === 'object' ? Object.values(text) : [text]) assert.equal(fillings(form), fillings(texts.en[key].other ?? texts.en[key]), `${language} ${key}`);
  }
}
// Every key is used, and every key used is there.
for (const key of Object.keys(texts.en)) assert.match(html + script, new RegExp(`['"]${key}['"]`), key + ' is not used');
for (const [, key] of [...html.matchAll(/data-(?:t|title|label|as)="(\w+)"/g), ...script.matchAll(/\bt\('(\w+)'/g)]) assert.ok(key in texts.en, key);

// Nothing is hard-coded: on the page only the product's name and examples of what a setup's rows look like; in the scripts no literal
// that reads as words, but the names of things.
const bare = html.replace(/<script>.*?<\/script>/gs, '').replace(/<[^>]*>/g, ' ').match(/[A-Za-z]+/g);
assert.deepEqual(bare, ['Tet']);
for (const [, value] of html.matchAll(/ (?:title|aria-label|placeholder|alt)="([^"]*)"/g)) assert.match(value, /=/, value);
const literals = [...script.matchAll(/'((?:[^'\\\n]|\\.)*)'|`((?:[^`\\]|\\.)*)`/g)].map(m => m[1] ?? m[2].replace(/\$\{(?:[^{}]|\{[^{}]*\})*\}/g, '')), words = /^[A-Z][a-z]+(?: |[.…!?]?$)|[a-z]{2,} [a-z]{2,} [a-z]{2,}/;
const codes = /^(?:[A-Z][a-z]+(?:[A-Z][a-z]+)*|Content-Type|plain pick|Root request failed)$/; // Keys, events, headers; and what stands in for the root's own words.
assert.deepEqual(literals.filter(text => words.test(text) && !codes.test(text)), []);
assert.ok(literals.length > 300);

// Czech counts in three ways.
globalThis.document = { documentElement: {}, querySelectorAll: () => [] };
translate('cs');
assert.deepEqual([1, 2, 4, 5, 0, 22].map(n => t('sessionCount', { n })), ['1 relace', '2 relace', '4 relace', '5 relací', '0 relací', '22 relací']);
assert.equal(document.documentElement.lang, 'cs');

// What the root warns of, each in plain words; not what the page shows elsewhere.
assert.deepEqual(warnings(''), []);
assert.deepEqual(warnings('device 020000000003 is no longer replayed: no such event; conflicts: 2'), []);
const warning = ['the timeline is full: 2 timeline events refused; the game goes on',
  'the root\'s journal holds about 5 h of 9 devices\' records, under the game\'s expected 12 h; a full journal stops the run',
  'device 020000000003 is no longer replayed: bad; conflicts: 1', 'invariant "hp" does not hold', 'invariant "all" threw',
  'invariants not checked: out of memory'].join('; ');
assert.deepEqual(warnings(warning), [{ title: 'Příliš mnoho zpráv pro všechny', detail: 'Neodeslaných: 2. Zbytek hry funguje.' },
  { title: 'Ústředně možná dojde místo', detail: 'Vystačí asi na 5 h a hra má trvat 12 h. Až dojde, hra se zastaví.' },
  { title: 'Něco ve hře není, jak má být', detail: 'hp. Hra běží dál. Co to znamená, ví její autor.' },
  { title: 'Jedna z kontrol, které hra má, nefunguje', detail: 'all. Hra běží dál. Co to znamená, ví její autor.' },
  { title: 'Hra se sama nekontroluje', detail: 'Jinak běží dál. out of memory' }]);
assert.deepEqual(warnings('anything new'), [{ title: 'Ústředna hlásí', detail: 'anything new' }]);

// Contrast: 4.5 for text, 3 for what marks a control or a state.
const variables = block => Object.fromEntries([...block.matchAll(/--([\w-]+):(#[0-9a-f]{6})\w*/g)].map(m => [m[1], m[2]]));
const light = variables(/:root\{[^}]*\}/.exec(css)[0]), dark = { ...light, ...variables(/:root\[data-theme=dark\]\{[^}]*\}/.exec(css)[0]) };
const bright = hex => [1, 3, 5].map(i => parseInt(hex.slice(i, i + 2), 16) / 255).map(c => c <= 0.03928 ? c / 12.92 : ((c + 0.055) / 1.055) ** 2.4).reduce((sum, c, i) => sum + c * [0.2126, 0.7152, 0.0722][i], 0);
const contrast = (a, b) => { const [x, y] = [bright(a), bright(b)].sort((p, q) => q - p); return (x + 0.05) / (y + 0.05); };
for (const theme of [light, dark]) {
  for (const ink of ['ink', 'muted', 'green', 'red', 'amber']) for (const ground of ['panel', 'page', 'field', 'lit']) if (theme[ink]) assert.ok(contrast(theme[ink], theme[ground]) >= (ink === 'amber' ? 3 : 4.5), `${ink} on ${ground}: ${contrast(theme[ink], theme[ground])}`);
  for (const fill of ['green-fill', 'red-fill']) assert.ok(contrast('#ffffff', theme[fill]) >= 4.5, fill);
  for (const mark of ['edge', 'focus']) assert.ok(contrast(theme[mark], theme.panel) >= 3, mark);
  assert.ok(contrast(theme.muted, theme.tag) >= 4.5);
}
// The bar's colours are the same in both: running, not connected, error, setting up, and paused with dark letters.
for (const fill of ['#204d3b', '#3d4a44', '#9e3f30', '#2f4b70']) assert.ok(contrast('#ffffff', fill) >= 4.5, fill);
assert.ok(contrast('#33240a', '#f2b73f') >= 4.5);
console.log('Page texts: the same in each language, nothing hard-coded, plurals and contrast passed');
