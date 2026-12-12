// Serves a site that firmware.py made: the page at /flasher/, the admin page at /flasher/admin/, under the headers of Studio's host, with its firmware/ beside it as on
// Pages; and the same firmware/ apart, at another origin and with CORS, as GitHub Pages serves it to a page elsewhere.
import { createServer } from 'node:http';
import { readFile } from 'node:fs/promises';
import { extname, join, normalize } from 'node:path';
const types = { '.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css', '.json': 'application/json', '.png': 'image/png', '.webp': 'image/webp', '.jpg': 'image/jpeg', '.webmanifest': 'application/manifest+json', '.wasm': 'application/wasm' };
function server(folder, prefix, head, port = 0) {
  const it = createServer(async (request, reply) => {
    const path = normalize(new URL(request.url, 'http://x').pathname);
    if (prefix && path === '/') { reply.writeHead(200, { ...head, 'Content-Type': 'text/html' }).end('Studio'); return; }
    try {
      const file = path.slice(prefix.length + 1).replace(/(^|\/)$/, '$1index.html'), data = await readFile(join(folder, file));
      reply.writeHead(200, { ...head, 'Content-Type': types[extname(file)] ?? 'application/octet-stream' }).end(data);
    } catch { reply.writeHead(404, head).end(); }
  });
  return new Promise(done => it.listen(+port, '127.0.0.1', () => done(it)));
}
/// `port`: of the firmware's server; by default any free one.
export async function serve(folder, { port } = {}) {
  const page = await server(folder, '/flasher', { 'Cross-Origin-Opener-Policy': 'same-origin', 'Cross-Origin-Embedder-Policy': 'require-corp', 'X-Content-Type-Options': 'nosniff' });
  const firmware = await server(join(folder, 'firmware'), '', { 'Access-Control-Allow-Origin': '*', 'X-Content-Type-Options': 'nosniff' }, port);
  const close = it => { it.closeAllConnections(); it.close(); };
  return {
    url: `http://127.0.0.1:${page.address().port}/flasher/`, index: `http://127.0.0.1:${firmware.address().port}/index.json`,
    close: () => { close(page); close(firmware); },
  };
}
