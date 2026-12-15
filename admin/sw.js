// Keeps the whole page, for when there is no network (docs/admin-internals.md). A new version comes as a whole, exactly as it was
// built or not at all, and is taken as the page is next opened: none that is open has any of it.
const files = {
  'app.js': '16b83e773868e9e7ec53920001918018423f863aaaf28fd16cd6d45b1391deb8',
  'browser-store.js': 'a7e65a71e0a539a4113403f0eaa5b1c899822e69677558d2f7bc8c3aa456f3b1',
  'core.js': '6a38fe354b87f8da58b85115d9e367917bc566c36d5d83b580f856cd41d74817',
  'core.wasm': '470af0be9ee83ac7364ed49a76ab375a351a1a3daf5f4e83239636b62b6ee829',
  'icon-192.png': '2f5ef2da3e116199dbf36e8e1285b6b7c0c38d5c5d5de98d62fd6bfd79d7c4c5',
  'icon-512.png': 'de692d8ae5cfbcdd1675b1ea80632000544eb5af12a9343440948620437297de',
  'index.html': 'b889bebb297849423f612393bffae28a59279fc94d2263afc91f9cf44617a96b',
  'live.js': 'ac8934d03c420f2423fd7a90ed27f388003c0bd55a9d40a69cfa02fe49b38f05',
  'manifest.webmanifest': '40a5b1bc1cb6fb882ac9609971c12fd1fa607ca74711889af1a681c74fc1b341',
  'root-link.js': '72e8d8f4cc41cb83fa2ebc2dbcecf5188184961319925f73bbe724e9170c5095',
  'root.js': '3b178b043d4f96c3039ace4aa3607bc254dab178ea6a0f6c54d5a3484ced9ee5',
  'root.wasm': 'b1abc990c39e662a0d8d5977d651ac50521f159e91774f7af258a17e22f566b3',
  'setups.d.ts': '861d516918acfdb705afacd77faeb4588a8406656e4c8bd87ed06135b859605d',
  'setups.js': 'ac9c1359622f03cb2285d43ea6cf1800e3d693cb52c817acedbe2108105e51da',
  'style.css': 'e4558e7a84f575e488a9914e58cdf7037a85fe8b7b59f7b235394a0eea831e5c',
  'usb.js': '4d57525a8e9995d2280320383e0d7190a05f8285d60cc0dd59733f2178229bc7',
};
const mine = 'tet-admin ' + registration.scope + ' ', name = mine + '2636adb7161536e95018973836e6b914a2bd9db45f573a74a4a8eb3738c1956f', isolated = false;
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
