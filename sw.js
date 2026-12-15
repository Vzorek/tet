// Keeps the whole page, for when there is no network (docs/admin-internals.md). A new version comes as a whole, exactly as it was
// built or not at all, and is taken as the page is next opened: none that is open has any of it.
const files = {
  'app.js': '095f5b1a13a7ba639eb19f7f30ef36980d0d6e837edf5ad2f9c78916db5b2c19',
  'esptool.js': 'd6a4b0b7c9b747a7370cfa976164a962f56332d5faa7c3b45cdb95a2a8b1d456',
  'flash.js': '18e981e44f2e74682473734ccb97e6bd78c0abb9f9e21e5010e7139910c8736e',
  'icon-192.png': '2f5ef2da3e116199dbf36e8e1285b6b7c0c38d5c5d5de98d62fd6bfd79d7c4c5',
  'icon-512.png': 'de692d8ae5cfbcdd1675b1ea80632000544eb5af12a9343440948620437297de',
  'index.html': '8ba48ba458c1dc47084d40879bd98f45b9e7cf59f0d5e0d766e10f694fa30e87',
  'licenses.txt': 'daa949b1bc943784e61fa4dca7cba0266e0f19619208e541fec01d88bcafb248',
  'manifest.webmanifest': '4ad2c9f6c2c9701fedfbac0fb864c8bcad3dbd5e3b61e3495bb807450a5d4083',
  'style.css': 'db60b932ee0a29dcbdb8bf35303bcf514b974b6170f8ea139ba72d0ee327c53a',
  'texts.js': '3c4623748ef26ac477501b32e1911f7e787e6625ba82cf3d724a6269e6e41c98',
};
const mine = 'tet-flasher ' + registration.scope + ' ', name = mine + '13d4607cfa3e57112e87bdf663c6a31943dc9a44997e2613f83e2820005059cd', isolated = false;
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
