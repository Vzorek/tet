import { initLive, renderMap } from './live.js';
const mode = new URLSearchParams(location.search).get('mode') === 'service' ? 'service' : 'browser';
const $ = id => document.getElementById(id);
let observedRoot = null, uploadedSetup = null, selectedPackage = null, pendingAssociation = null;
let state = { revision: 0, setups: [], sessions: [] }, store, busy = false, dirty = false;
const setupForm = $('setup-form');
function notice(message, error = false) { $('notice').textContent = message; $('notice').className = error ? 'error' : ''; }
function lock(value) { busy = value; document.querySelectorAll('button,input,textarea,select').forEach(e => e.disabled = value); rootButtons(); }
function view(name) {
  for (const section of ['setups','sessions','root','live']) { $(section + '-view').hidden = section !== name; $('show-' + section).classList.toggle('active', section === name); }
}
function edit(setup) {
  if (dirty && !confirm('Discard unsaved setup edits?')) return;
  for (const key of ['id','name','game','info','assignments','cards']) setupForm.elements[key].value = setup?.[key] ?? '';
  cardRowCount(); dirty = false;
}
function cardRowCount() {
  const rows = setupForm.elements.cards.value.split('\n').filter(line => line.trim()).length;
  $('card-row-count').textContent = rows ? '(' + rows + ')' : '';
}
function row(name, detail) {
  const item = document.createElement('div'); item.className = 'row';
  const title = document.createElement('strong'); title.textContent = name;
  const subtitle = document.createElement('small'); subtitle.textContent = detail;
  item.append(title, subtitle); return item;
}
function render() {
  $('revision').textContent = 'WORKSPACE REVISION ' + state.revision;
  $('setup-count').textContent = state.setups.length; $('session-count').textContent = state.sessions.length;
  $('setup-list').replaceChildren(); $('session-list').replaceChildren(); $('session-setup').replaceChildren();
  const selectedDraft = $('root-draft').value; $('root-draft').replaceChildren();
  for (const setup of state.setups) {
    const item = row(setup.name, setup.game); item.tabIndex = 0; item.setAttribute('role','button');
    item.onclick = () => { if (!busy) edit(setup); }; item.onkeydown = e => { if (e.target === item && e.key === 'Enter') item.click(); }; $('setup-list').append(item);
    const download = document.createElement('button'); download.type = 'button'; download.textContent = 'Export setup';
    download.onclick = e => { e.stopPropagation(); exportSetup('export-setup', setup.id); }; item.append(download);
    const option = document.createElement('option'); option.value = setup.id; option.textContent = setup.name; $('session-setup').append(option);
  }
  for (const session of state.sessions) {
    const option = document.createElement('option'); option.value = session.id; option.textContent = session.name; $('root-draft').append(option);
    const item = row(session.name, session.setup.name + ' · Seed ' + session.seed + ' · Draft');
    const details = document.createElement('details'), summary = document.createElement('summary'), bytes = document.createElement('pre');
    summary.textContent = 'Setup snapshot'; bytes.textContent = session.setup.game + (session.setup.info ? ' ' + session.setup.info : '') + '\n' + session.setup.assignments + (session.setup.cards ? '\nCard rows:\n' + session.setup.cards : '');
    details.append(summary, bytes); item.append(details);
    for (const a of session.associations || []) {
      const history = document.createElement('pre');
      history.textContent = `Recorded runtime session ${a.session}\nRoot ${a.root} · Run ${a.run}\nGame ${a.game} · Setup ${a.setup}`;
      item.append(history);
    }
    const download = document.createElement('button'); download.type = 'button'; download.textContent = 'Export frozen setup';
    download.onclick = () => exportSetup('export-session-setup', session.id); item.append(download); $('session-list').append(item);
  }
  if (state.sessions.some(s => s.id === selectedDraft)) $('root-draft').value = selectedDraft;
  rootButtons(); renderMap();
  for (const kind of ['setup','session']) if (!state[kind === 'setup' ? 'setups' : 'sessions'].length) {
    const text = document.createElement('p'); text.className = 'empty'; text.textContent = kind === 'setup' ? 'No setups yet. Create your first game setup to get started.' : 'No sessions yet. Save a setup, then create a session draft.'; $(kind+'-list').append(text);
  }
}
async function execute(fields, quiet = false) {
  if (busy) return null;
  lock(true);
  try {
    const result = await store.execute(new URLSearchParams(fields).toString());
    if (result.status !== 200) throw new Error(result.error || 'Operation failed');
    state = result.state; render(); if (!quiet) notice(fields.op === 'list' ? 'Workspace ready.' : fields.op.startsWith('export-') ? 'Setup exported. Root validation is still required before use.' : 'Saved.'); return result;
  } catch (error) { notice(error.message + ' Your unsaved form is preserved. Reload the page before retrying a conflict.', true); return null; }
  finally { lock(false); }
}
async function exportSetup(op, id) {
  if (dirty && !confirm('Export the last saved setup? Unsaved edits are not included.')) return;
  const result = await execute({ op, id, revision: state.revision });
  if (!result) return;
  const bytes = Uint8Array.from(result.artifact.match(/../g), hex => parseInt(hex, 16));
  if (window.BricksDownloads) {
    window.BricksDownloads.save(id + '.tet-setup', btoa(Array.from(bytes, b => String.fromCharCode(b)).join('')));
    notice('Choose where to save the setup file.'); return;
  }
  const url = URL.createObjectURL(new Blob([bytes], {type:'application/octet-stream'}));
  const link = document.createElement('a'); link.href = url; link.download = id + '.tet-setup';
  document.body.append(link); link.click(); link.remove(); setTimeout(() => URL.revokeObjectURL(url), 1000);
}
setupForm.addEventListener('input', () => { dirty = true; cardRowCount(); });
window.addEventListener('beforeunload', e => { if (dirty) { e.preventDefault(); e.returnValue = ''; } });
setupForm.onsubmit = async e => { e.preventDefault(); const data = Object.fromEntries(new FormData(setupForm));const wasNew=!data.id;
  if (await execute({ op:'save-setup',revision:state.revision,...data })) { dirty=false; if(wasNew) setupForm.elements.id.value=state.setups.at(-1).id; }
};
$('session-form').onsubmit = async e => { e.preventDefault(); await execute({ op:'create-session',revision:state.revision,...Object.fromEntries(new FormData(e.target)) }); };
$('new-setup').onclick = () => edit(null);
$('show-root').onclick = () => view('root');
$('show-setups').onclick = () => view('setups'); $('show-sessions').onclick = () => view('sessions');
$('show-live').onclick = () => view('live');
initLive({ execute, state: () => state, busy: () => busy, notice });
$('mode-label').textContent = mode === 'browser' ? 'Browser workspace' : 'Service workspace';
$('storage-detail').textContent = mode === 'browser' ? 'Stored in this browser. Clearing site data removes this workspace.' : 'Stored by the local service on disk.';
$('switch-mode').textContent = mode === 'browser' ? 'Use service storage →' : 'Use browser storage →'; $('switch-mode').href = '?mode=' + (mode === 'browser' ? 'service' : 'browser');
lock(true);
try {
  store = mode === 'browser' ? await (await import('./browser-store.js')).openBrowserStore() : {
    async execute(command) { const response = await fetch('/api/workspace', { method:'POST', headers:{ 'Content-Type':'application/x-www-form-urlencoded', 'X-Bricks-Admin':'1' }, body:command }); return response.json(); },
  };
  lock(false); await execute({ op:'list' });
} catch (error) { notice('Cannot open workspace: ' + error.message, true); }

function rootButtons() {
  const selectedDraft = state.sessions.find(s => s.id === $('root-draft').value);
  const historyFull = (selectedDraft?.associations?.length || 0) >= 16;
  $('create-root').title = historyFull ? 'This draft has 16 recorded runs. Create another draft before another run.' : '';
  $('save-association').disabled = busy || !pendingAssociation || !state.sessions.length;
  $('install-package').disabled = busy || !selectedPackage || !observedRoot || observedRoot.running !== '0';
  $('use-package-name').disabled = busy || !selectedPackage;
  $('start-root').disabled = busy || !observedRoot || observedRoot.session === '0000000000000000' || observedRoot.running === '1';
  $('pause-root').disabled = busy || !observedRoot || observedRoot.session === '0000000000000000' || observedRoot.running !== '1';
  $('upload-root').disabled = busy || !observedRoot || !state.sessions.length;
  $('create-root').disabled = busy || !observedRoot || observedRoot.running !== '0' || !uploadedSetup || uploadedSetup.mac !== observedRoot.mac || uploadedSetup.draft !== $('root-draft').value || historyFull;
}
function showRoot() {
  $('root-status').textContent = observedRoot ? `Root ${observedRoot.mac}\nSession ${observedRoot.session}\nRun ${observedRoot.run} · Sequence ${observedRoot.seq}\n${observedRoot.running === '1' ? 'Running' : 'Paused / idle'} · Error: ${observedRoot.error}` : 'Status unknown. Refresh before sending another command.';
  rootButtons();
}
async function rootCommand(op, extra = {}) {
  if (busy) return;
  const inspection = op === 'inspect-package';
  const expected = observedRoot ? Object.fromEntries(['mac','session','run','seq','running'].map(key => [key, observedRoot[key]])) : {};
  if (!inspection) { observedRoot = null; showRoot(); }
  lock(true);
  try {
    const response = await fetch('/api/root', {method:'POST', headers:{'Content-Type':'application/x-www-form-urlencoded','X-Bricks-Admin':'1'}, body:new URLSearchParams({op,...(['status','catalog','session'].includes(op) || inspection ? {} : expected),...extra})});
    const result = await response.json();
    if (!response.ok) throw new Error(result.error || 'Root request failed');
    if (!inspection) { observedRoot = result.observed; showRoot(); }
    notice(inspection ? 'Package inspected. Nothing sent to root.' : op === 'status' ? 'Root status refreshed.' : 'Root acknowledged ' + op + '. Observed state updated.');
    return result;
  } catch (error) { notice(error.message + ' No automatic retry was made. Refresh and inspect the root before retrying.', true); }
  finally { lock(false); }
}
$('refresh-root').onclick = () => rootCommand('status');
$('root-draft').onchange = () => { uploadedSetup = null; $('root-upload').textContent = 'Upload the selected frozen setup before creating a session.'; rootButtons(); };
$('upload-root').onclick = async () => {
  const draft = $('root-draft').value;
  const exported = await execute({op:'export-session-setup', id:draft, revision:state.revision});
  if (!exported) return;
  uploadedSetup = null;
  const result = await rootCommand('upload', {artifact:exported.artifact});
  if (result) { uploadedSetup = {id:result.object, mac:result.observed.mac, draft}; $('root-upload').textContent = 'Stored setup ' + result.object + '. Root validation happens when creating the session.'; rootButtons(); }
};
$('create-root').onclick = async () => {
  if (!uploadedSetup || !confirm('Create and load a new paused session on this root? This replaces its loaded session.')) return;
  const draft = $('root-draft').value;
  const result = await rootCommand('create', {setup:uploadedSetup.id});
  if (result) { pendingAssociation = result.runtime; showAssociation(); await saveAssociation(draft); }
};
$('start-root').onclick = () => { if (confirm('Start the observed run on the connected root?')) rootCommand('start'); };
$('pause-root').onclick = () => rootCommand('pause');
rootButtons();

$('package-file').onchange = async () => {
  const file = $('package-file').files[0];
  selectedPackage = null;
  $('package-detail').textContent = 'No package selected.';
  $('package-receipt').textContent = 'Nothing installed from this selection.';
  rootButtons();
  if (!file) return;
  if (!file.size || file.size > 65536) { notice('Choose a nonempty binary package no larger than 64 KiB.', true); return; }
  let artifact;
  lock(true);
  try { artifact = Array.from(new Uint8Array(await file.arrayBuffer()), b => b.toString(16).padStart(2,'0')).join(''); }
  catch (error) { notice('Cannot read package: ' + error.message, true); return; }
  finally { lock(false); }
  const result = await rootCommand('inspect-package', {artifact});
  if (!result) return;
  selectedPackage = {artifact, ...result.package};
  const p = result.package;
  $('package-detail').textContent = `${p.name} · Revision ${p.revision}\nObject ${p.id} · ${p.size} bytes\nRequires ${p.root} root · ${p.pausable ? 'Pausable' : 'Not pausable'}\n` + p.classes.map(c => `${c.name}${c.guest ? ' (card guest)' : ''}: ${c.adapters.join(', ') || 'no device adapters'}`).join('\n');
  rootButtons();
};
$('install-package').onclick = async () => {
  if (!selectedPackage || !confirm(`Install ${selectedPackage.name} revision ${selectedPackage.revision} on the observed root? Future sessions use the newest installed revision by game name.`)) return;
  $('package-receipt').textContent = 'Awaiting root acknowledgment…';
  const result = await rootCommand('install-package', {artifact:selectedPackage.artifact});
  $('package-receipt').textContent = result ? `Root ${result.observed.mac} verified stored package ${result.object}.` : 'Installation outcome unconfirmed. Inspect the root before retrying.';
};
$('use-package-name').onclick = () => {
  if (!selectedPackage) return;
  setupForm.elements.game.value = selectedPackage.name;
  dirty = true;
  view('setups');
  notice('Game name filled in. Review and save the setup.');
};

function showAssociation() {
  $('runtime-session').textContent = pendingAssociation ? `Verified session ${pendingAssociation.id}\nRoot ${pendingAssociation.root} · Run ${pendingAssociation.run}\nGame ${pendingAssociation.game} · Setup ${pendingAssociation.setup}` : 'No verified runtime session read yet.';
  rootButtons();
}
async function saveAssociation(draft) {
  if (!pendingAssociation) return;
  const r = pendingAssociation;
  const saved = await execute({op:'record-session', revision:state.revision, id:draft, artifact:r.artifact, root:r.root, run:r.run});
  if (saved) notice('Runtime session association saved. Live status still comes from the root.');
  else notice('Runtime session exists, but its association was not saved. Reload the workspace, read the current session and link it; do not create another session to retry this save.', true);
}
$('save-association').onclick = () => saveAssociation($('root-draft').value);
$('read-session').onclick = async () => {
  pendingAssociation = null; showAssociation();
  const result = await rootCommand('session');
  if (result) { pendingAssociation = result.runtime; showAssociation(); }
};
$('refresh-catalog').onclick = async () => {
  $('game-catalog').replaceChildren();
  const result = await rootCommand('catalog');
  if (!result) return;
  if (!result.games.length) $('game-catalog').textContent = 'No games stored on this root.';
  for (const game of result.games) {
    const item = row(game.name, `Revision ${game.revision} · ${game.id} · ${game.selected ? 'Selected for new sessions' : 'Older revision'}`);
    const use = document.createElement('button'); use.textContent = 'Use game name';
    use.onclick = () => { setupForm.elements.game.value = game.name; dirty = true; view('setups'); notice('Review and save the setup.'); };
    item.append(use);
    $('game-catalog').append(item);
  }
};
