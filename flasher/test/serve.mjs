// Serves a folder at /flasher/, under the headers of Studio's host.
import { createServer } from 'node:http';
import { readFile } from 'node:fs/promises';
import { extname, join, normalize } from 'node:path';
const types = { '.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css', '.json': 'application/json', '.png': 'image/png', '.webmanifest': 'application/manifest+json' };
export async function serve(folder) {
  const server = createServer(async (request, reply) => {
    const path = normalize(new URL(request.url, 'http://x').pathname);
    const head = { 'Cross-Origin-Opener-Policy': 'same-origin', 'Cross-Origin-Embedder-Policy': 'require-corp', 'X-Content-Type-Options': 'nosniff' };
    if (path === '/') { reply.writeHead(200, { ...head, 'Content-Type': 'text/html' }).end('Studio'); return; }
    try {
      const file = path.slice('/flasher/'.length) || 'index.html', data = await readFile(join(folder, file));
      reply.writeHead(200, { ...head, 'Content-Type': types[extname(file)] ?? 'application/octet-stream' }).end(data);
    } catch { reply.writeHead(404, head).end(); }
  });
  await new Promise(done => server.listen(0, '127.0.0.1', done));
  return { url: `http://127.0.0.1:${server.address().port}/flasher/`, close: () => { server.closeAllConnections(); server.close(); } };
}
