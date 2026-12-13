// Keeps the whole page, for when there is no network (docs/admin-internals.md). A new version comes as a whole, exactly as it was
// built or not at all, and is taken as the page is next opened: none that is open has any of it.
const files = {
@FILES@};
const mine = '@NAME@ ' + registration.scope + ' ', name = mine + '@VERSION@', isolated = @ISOLATED@;
const integrity = hash => 'sha256-' + btoa(String.fromCharCode(...hash.match(/../g).map(byte => parseInt(byte, 16))));
/// Some hosts lead index.html elsewhere.
const at = file => file === 'index.html' ? './' : file;
addEventListener('install', event => event.waitUntil((async () => {
  const cache = await caches.open(name);
  await cache.addAll(Object.entries(files).map(([file, hash]) => new Request(at(file), { cache: 'reload', integrity: integrity(hash) })));
})()));
addEventListener('activate', event => event.waitUntil((async () => {
  for (const key of await caches.keys()) if (key.startsWith(mine) && key !== name) await caches.delete(key);
  await clients.claim();
})()));
addEventListener('fetch', event => {
  const { method, url } = event.request, { origin, pathname } = new URL(url), path = (origin + pathname).slice(registration.scope.length);
  // A folder is its index.html, as the app's admin/ (docs/flasher.md#the-site).
  const file = path.endsWith('/') || !path ? path + 'index.html' : path;
  if (method !== 'GET' || !(origin + pathname).startsWith(registration.scope) || !Object.hasOwn(files, file)) return;
  event.respondWith((async () => {
    const response = await (await caches.open(name)).match(at(file)) ?? await fetch(event.request);
    if (!isolated) return response;
    const headers = new Headers(response.headers);
    headers.set('Cross-Origin-Opener-Policy', 'same-origin'); headers.set('Cross-Origin-Embedder-Policy', 'require-corp');
    return new Response(response.body, { status: response.status, statusText: response.statusText, headers });
  })());
});
