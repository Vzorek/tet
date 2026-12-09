import { createServer } from "node:http";
import { readFile, realpath } from "node:fs/promises";
import { fileURLToPath } from "node:url";
import { resolve, sep, extname } from "node:path";
import { randomBytes } from "node:crypto";
import { runProject } from "./operations.mjs";
const web = fileURLToPath(new URL("../dist/web", import.meta.url));
const mime = {
  ".html": "text/html",
  ".js": "text/javascript",
  ".css": "text/css",
  ".json": "application/json",
  ".wasm": "application/wasm",
  ".svg": "image/svg+xml",
  ".ttf": "font/ttf",
};
export async function serve(workspace, { port = 0 } = {}) {
  const token = randomBytes(24).toString("hex");
  let origin,
    operation = false;
  const server = createServer(async (req, res) => {
    res.setHeader("Cross-Origin-Opener-Policy", "same-origin");
    res.setHeader("Cross-Origin-Embedder-Policy", "require-corp");
    res.setHeader("X-Content-Type-Options", "nosniff");
    res.setHeader("Cache-Control", "no-store");
    const json = (status, value) => {
      res.writeHead(status, { "Content-Type": "application/json" });
      res.end(JSON.stringify(value));
    };
    try {
      if (
        req.headers.host !== new URL(origin).host ||
        (req.headers.origin && req.headers.origin !== origin)
      )
        return json(403, { error: "Untrusted origin" });
      const path = new URL(req.url, origin).pathname;
      if (path.startsWith("/api/tet/")) {
        if (req.headers.authorization !== "Bearer " + token)
          return json(401, { error: "Missing Studio access token" });
        if (path === "/api/tet/project" && req.method === "GET")
          return json(200, await workspace.read());
        if (req.method !== "POST")
          return json(405, { error: "Method not allowed" });
        const chunks = [];
        let size = 0;
        for await (const chunk of req) {
          size += chunk.length;
          if (size > 3 * 1024 * 1024) throw Error("Request too large");
          chunks.push(chunk);
        }
        const input = JSON.parse(
          Buffer.concat(chunks).toString("utf8") || "{}",
        );
        if (path === "/api/tet/project")
          return json(200, await workspace.save(input.project, input.revision));
        if (path === "/api/tet/build" || path === "/api/tet/test") {
          if (operation)
            return json(409, { error: "A build or test is already running" });
          operation = true;
          try {
            const result = await runProject((await workspace.read()).project, {
              simulate: path.endsWith("/test"),
            });
            return json(200, {
              ...result,
              packageBytes: undefined,
              packageHex: result.packageBytes
                ? Buffer.from(result.packageBytes).toString("hex")
                : undefined,
            });
          } finally {
            operation = false;
          }
        }
        return json(404, { error: "Unknown operation" });
      }
      if (req.method !== "GET" && req.method !== "HEAD")
        return json(405, { error: "Method not allowed" });
      const file = await realpath(
        resolve(
          web,
          "." + decodeURIComponent(path === "/" ? "/index.html" : path),
        ),
      );
      if (!file.startsWith(web + sep))
        return json(403, { error: "Invalid asset path" });
      const bytes = await readFile(file);
      res.writeHead(200, {
        "Content-Type": mime[extname(file)] ?? "application/octet-stream",
      });
      res.end(req.method === "HEAD" ? undefined : bytes);
    } catch (e) {
      if (!res.headersSent)
        json(e.code === "ENOENT" ? 404 : 409, {
          error: String(e.message ?? e),
        });
      else res.end();
    }
  });
  await new Promise((resolve, reject) => {
    server.once("error", reject);
    server.listen(port, "127.0.0.1", resolve);
  });
  origin = "http://127.0.0.1:" + server.address().port;
  return {
    server,
    url: origin + "/#tet=" + token,
    token,
    origin,
    close: () =>
      new Promise((resolve, reject) => {
        server.close((e) => (e ? reject(e) : resolve()));
        server.closeIdleConnections();
      }),
  };
}
