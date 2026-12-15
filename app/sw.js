// Keeps the whole page, for when there is no network (docs/admin-internals.md). A new version comes as a whole, exactly as it was
// built or not at all, and is taken as the page is next opened: none that is open has any of it.
const files = {
  'THIRD-PARTY-NOTICES.txt': 'fb7e76854200cd68c10c8780d6c7b681f482e0489075914d80ab51ef8d6c67b8',
  'admin/app.js': '16b83e773868e9e7ec53920001918018423f863aaaf28fd16cd6d45b1391deb8',
  'admin/browser-store.js': 'a7e65a71e0a539a4113403f0eaa5b1c899822e69677558d2f7bc8c3aa456f3b1',
  'admin/core.js': '6a38fe354b87f8da58b85115d9e367917bc566c36d5d83b580f856cd41d74817',
  'admin/core.wasm': '470af0be9ee83ac7364ed49a76ab375a351a1a3daf5f4e83239636b62b6ee829',
  'admin/icon-192.png': '2f5ef2da3e116199dbf36e8e1285b6b7c0c38d5c5d5de98d62fd6bfd79d7c4c5',
  'admin/icon-512.png': 'de692d8ae5cfbcdd1675b1ea80632000544eb5af12a9343440948620437297de',
  'admin/index.html': 'bf94b2cc0d5c91a86e0c8ce0598dc5f9b958e085d3fbb6487258975b00f36def',
  'admin/live.js': 'ac8934d03c420f2423fd7a90ed27f388003c0bd55a9d40a69cfa02fe49b38f05',
  'admin/manifest.webmanifest': '40a5b1bc1cb6fb882ac9609971c12fd1fa607ca74711889af1a681c74fc1b341',
  'admin/root-link.js': '72e8d8f4cc41cb83fa2ebc2dbcecf5188184961319925f73bbe724e9170c5095',
  'admin/root.js': '3b178b043d4f96c3039ace4aa3607bc254dab178ea6a0f6c54d5a3484ced9ee5',
  'admin/root.wasm': 'b1abc990c39e662a0d8d5977d651ac50521f159e91774f7af258a17e22f566b3',
  'admin/setups.d.ts': '861d516918acfdb705afacd77faeb4588a8406656e4c8bd87ed06135b859605d',
  'admin/setups.js': 'ac9c1359622f03cb2285d43ea6cf1800e3d693cb52c817acedbe2108105e51da',
  'admin/style.css': 'e4558e7a84f575e488a9914e58cdf7037a85fe8b7b59f7b235394a0eea831e5c',
  'admin/usb.js': '4d57525a8e9995d2280320383e0d7190a05f8285d60cc0dd59733f2178229bc7',
  'assets/2026-dark-BIQNhy9Q.json': '92e2b3b52166fccad9c58fd077be298f968f221e7d685b3ddbc10c2ae0c4b34b',
  'assets/2026-light-Ck2OIP8O.json': '3d81ace4ec16c8f30c501e8b6017619f1716724f469a7217516bc5db9b2789da',
  'assets/JSONC.tmLanguage-DGdrviQG.json': '8d271fb168bef199f8568264b0c920e9af0c505006674bbcd6b7f8ee109cbda9',
  'assets/TypeScript.tmLanguage-B8aV4xMT.json': '5422ec4b90f842fd729a43e95a5d31e41382c94623fb3c93e127e4ef582998c9',
  'assets/TypeScriptReact.tmLanguage-Ii5i6L-Z.json': '6873461fb8e634046ee0cfafb41aa8ccdf87ec2f8c201bf2cac0a941e058280a',
  'assets/_.contribution-yLVugOC6.js': '0e1ec80b80aad7676595004a892e91cc1d3b1c83dfadd3165a767bd4129190ae',
  'assets/__vite-browser-external-9wXp6ZBx.js': 'ffb8ae68fda0222e47efaa14ab3bc0920ea18a35a4df842fb0b5aac067e28639',
  'assets/__vite-browser-external-BIHI7g3E.js': '82507b0bb9ac4affaeb17c40968d830cbd6d14a2ffa04d8994faf1a78e58e1b5',
  'assets/_commonjsHelpers-CqkleIqs.js': '4c81dcd54e7e877a79145c4c6fde30ac0e8d857f412b73f48f6970e5d7eab938',
  'assets/_commonjsHelpers-l8zw1Ulh.js': '4c81dcd54e7e877a79145c4c6fde30ac0e8d857f412b73f48f6970e5d7eab938',
  'assets/codicon-B6sCpQQK.ttf': 'eb104f59722297d3812afccab6ab8d7d935b641799b67b3fec380bb66a200321',
  'assets/dark_modern-DjNuLzCv.json': '24e2c79cd2c37769a83f1a89c5e97c8107fd0ec084cd7a021c2ab835d3809074',
  'assets/dark_vs-HiVtBCT7.json': '38db2163183afd088cf621115087b60a23726856488eabc9fb893aff15b35470',
  'assets/diff_wasm_bg-DOQYEGe4-DOQYEGe4.wasm': 'df4d74c3bf0ca2f97b42e3501011261008cddb353c88e6005e42a21a88696788',
  'assets/dist-VI1E4dFk.js': '09cce0b7d69cd9efef4eea181d349a7b51e403c65ffce824b07b36ef9d367a55',
  'assets/dist-bHL0oTJs.js': '8aa2793d4a05d4f1ad3b61c5aca5a84b7f73c250a7d62a5245a7ed82c6d0a622',
  'assets/editor-BmEu-tBl.css': '317b8bc6f4d071575612158608a3152eaef77c2af0334bbb8341c4d3c5059336',
  'assets/editor.api-DtVQX2bd.js': '8a3ed9b00ad03e9872409de6bcd8adf0b7e9c0411c5d66b786f4cfb711a234cf',
  'assets/editor.worker-tB4um93s.js': '4e1599ff1fe93f8fe1ab02706280d5be6a94e4a3b596939651946f2fa533ec84',
  'assets/fake-DXkbmQ09.html': 'dfa91b189b7df71b814d1f3ef98ce5d561309de2c069cd23c49d45c76bd947d5',
  'assets/hc_black-DVuf3XgW.json': '1551bcb764405d8dc0d8945aa16701bd0602d4c217503e4c22c1dcaf8c939e59',
  'assets/hc_light-vGZ7P-MS.json': '1e9f335cc039264ed7ae5b32e3c23fa6d93731dd30bcd1c3e37ce91a07ae5ed7',
  'assets/iconv-lite-umd-BCrMmqF8.js': '576363d73136432b0ec11e7c69e3bd5c7ddc1bef1c4c734323efdd5851cb4ef4',
  'assets/index-BL65gwVa.css': '1f99a21dc468705ce0d36b43d10cc61badb3b7790f1e19b5fd15b48652e00c45',
  'assets/index-BsshGP1F.html': '12328aeef34eb43bdc89c750b69e7d18914cfd1cbadb3099ac85b0bef20afce0',
  'assets/index-D63Yj1HT.js': '761045ba5364167306a1255bb9e67bffa275ad768ed239b77d448e46b2cf9636',
  'assets/index-DHAJaUGq.js': 'cade06bf087dc9ba06a34e3a659adf398326084a93c8d1be98c70de210414843',
  'assets/json.worker-BOEogQkS.js': '768bfe4b809eaaec77613abf743a6ea8f252634504a5d7fa1aa298311e649c60',
  'assets/jsonMode-C_surqYz.js': '0961d4566c5c4737dbf6f4b1468ad7f6937859ed219d9cae96adfa865956035f',
  'assets/layout.contribution.darwin-DZWB5YXR.js': '4b0e126f9620f7dac49447fd5028dbb113b23547b727fe67f6470c62a6b4dcba',
  'assets/layout.contribution.linux-5OtfaPBe.js': 'c9580347e533dad065593012e2eace008ef9f2a48aabd7633c11c198308a2ae5',
  'assets/layout.contribution.win-BYbPsVeJ.js': '87cbe32b35615cd5773583a22a3175ee6de06d63a09e0a24c8165756a71c5799',
  'assets/light_modern-CwGMhr_x.json': '1717b4ef96565d127bbb45da8c0a96dba0dae93a1c79db3891a2e267f692a03b',
  'assets/light_vs-CVY2fmuV.json': 'fa7d01466a6a32a2b7be30529d12b1fec528959aa5e9938e1a9802550bf19a52',
  'assets/main-EPZgSV-u.js': '606478f76c4b1623ae13b4f5a344f916a6451fcb4e56459a564d85a027be9f3f',
  'assets/main2-C1ylOEbb.js': '25f0b3094a8d3ac39cb90fdb6ddd6a1baf6ae1c5bc85ba05bea192a7d1d30450',
  'assets/onig-Du5pRr7Y.wasm': 'fd885c2d12e5951e59d761ebd4a006e06254b1491fd6f530c92b69fb4d8d77d9',
  'assets/preload-helper-PPVm8Dsz.js': '0bcb72f8ec0d95f592f3a84b3554b9ef5a5325ff5416a9114d6913e03c1c9eb4',
  'assets/register-oFuNNh91.js': '59f77bc917566695a50862f218233cbeb60a1b1f5658e87212f49a35061d8c3e',
  'assets/service-worker-DItcxrIc.js': '1b8082ce6d1486b81bbd2b37a4d52d42340ce647d6173fed410eb43832efc584',
  'assets/seti-BYvugthT.woff': 'b127762058f89b37b08d76185e3b0558f5c28859e39a3840a27cb28b9739d6e2',
  'assets/seti-circular-128x128-CYuPgbUg.png': '11d2fb31feef677615bbcfd838e80d4c8759f87b21dbe859d190be5d2e93b52d',
  'assets/snippets.tmLanguage-Bt1Bw9n-.json': '86702a6be211a3826f98d1ced5104395445f2f9b4cb114ce6ca13d9d408b2e29',
  'assets/ts.worker-DMPaGtOY.js': 'e2e5c506b339c98c1c3caa7d233f258ab1b398be8463d84f9581cb2178f921bd',
  'assets/tsMode-DFenxEob.js': '85f04efc39185a479b7c9eaa0496e37b94b2adf0f6462a60a02d10c4b0850d20',
  'assets/typescript-BgDXb0oW.code-snippets': '1340ce36096ce54f1e45b2833a18331b7b414a211e17cfb890c7bdf4c2703367',
  'assets/vs-seti-icon-theme-u1jNg7i1.json': 'bbc6de399ac76b43a986237ae86dc714d0fee2df906924cba495d442b9a0066c',
  'assets/webWorkerExtensionHostIframe-Cln55oZg.html': 'a48e095faa0acd38215ace076fd98ec7e7d263354061f46774680e6d1c431328',
  'assets/worker-CB3Qhd04.js': '8ebcf4e5c8ee8f2c1bc02f32af7ea679b6685e8ed6edb66de3802471dbb4ad6a',
  'assets/worker-Cg1-lY2G.js': 'f25c9c3b1a6dfd94a4b64d6d82963b43aa21c6bac3397a65896e498c518b5053',
  'compiler/compiler.js': 'ad83624e5499fc739af5d904be796ead98437a3737f8b8a30f195c76d682673f',
  'compiler/esbuild.wasm': '92c182cd141115f33ad08ad1d29b38f00f6292d38c3fe7ef85c11775407b54fb',
  'compiler/z3-built.js': 'b4f415b242888af4ae3e5b044f6eb4947bb0605233e61ed70b40cb07739c4a04',
  'compiler/z3-built.wasm': 'c737495e26c616b7844d2d574b207e20facd4df0b08b711b2bdf8a00dac95f03',
  'deployment-core/root.js': 'c1ca38e8ad89e100ccdcda674ad9db6ac1572a07a1cffc5fccefb31793db6751',
  'deployment-core/root.wasm': '29c40666442732a1ff35a5da5dd388a74b180108043a8c8ee45ba8302e43ec58',
  'index.html': '3caec48f25e4c3a108a40af46e300a14d621c949f5d6e4b01f2a9223169853ad',
  'simulator/agent.js': 'a71d63c1730d652242a27a44211404ee6f9b6fb6d49c7a8b0d488409c4767454',
  'simulator/app.js': '16b83e773868e9e7ec53920001918018423f863aaaf28fd16cd6d45b1391deb8',
  'simulator/buttons.js': '613d541fd62172989a287940298858411ca1f186d4a13fb18e41d33ff8d0797a',
  'simulator/index.html': '3f86e9cacb782d63f84ca7f3772f81f96ded86cb50f1eb1d46ba080b7792b8a4',
  'simulator/isolated.js': 'ebe89ec6dad987a9089fa8365665fd762f486135f167fd6c41291c814c4e461e',
  'simulator/live.js': 'ac8934d03c420f2423fd7a90ed27f388003c0bd55a9d40a69cfa02fe49b38f05',
  'simulator/setups.js': 'ac9c1359622f03cb2285d43ea6cf1800e3d693cb52c817acedbe2108105e51da',
  'simulator/simulator.css': '4573998603b9688a8bc9763b1a2260f2e7eed9ba9b8a6bf27568a772a4cb3010',
  'simulator/simulator.js': '51834538d1b9ef2938b6cf0c1327f209c96a417036270b1e7acdae433a232ce7',
  'simulator/style.css': 'e4558e7a84f575e488a9914e58cdf7037a85fe8b7b59f7b235394a0eea831e5c',
  'simulator/trace.js': '3b423b69853bcb58e98d8f834f933806bff5f4c67f87e68ba2184dc8df10cebf',
  'simulator/worker.js': 'bd9865c4e6f3bd7248b34e4940558d2b710a2a7687bd9c152af5530b178c9cb9',
  'wasm/tet_simulator.js': 'e554164543223c6cc009cac6525d50d731dc3f9884f70853b0bd15dab8612c27',
  'wasm/tet_simulator.wasm': '567114191341cdd7f52f2942bcae1ac11ce1ff157bee3998e09f3a65a3a00f6f',
};
const mine = 'tet-app ' + registration.scope + ' ', name = mine + 'd36212662a795523de5b9a019c859bd7f4935669ae153f41aa1641d953b6e9ff', isolated = true;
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
