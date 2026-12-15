import { createServer } from "node:http";
import { lstat, mkdir, readFile, realpath, rm, writeFile } from "node:fs/promises";
import { fileURLToPath } from "node:url";
import { dirname, join, resolve, sep, extname } from "node:path";
import { createHash, randomBytes } from "node:crypto";
import { hostname } from "node:os";
import { runProject } from "./operations.mjs";
import { AdminStore, RootHost, adminWeb, holdFolder } from "./admin.mjs";
import { PageChannel, announce, withdraw, sessionFolder, projectId } from "./agent.mjs";
import { SimulatedSession } from "./session.mjs";
const web = fileURLToPath(new URL("../dist/web", import.meta.url));
const admin = fileURLToPath(adminWeb).replace(/[\\/]$/, "");
/// The largest request of the admin page, as the admin service takes them (admin/include/bricks/admin).
const adminLimits = { "/api/root": 2 * 64 * 1024 + 1024, "/api/workspace": 73728, "/api/host": 4096 };
const mime = {
  ".html": "text/html",
  ".js": "text/javascript",
  ".css": "text/css",
  ".json": "application/json",
  ".wasm": "application/wasm",
  ".svg": "image/svg+xml",
  ".ttf": "font/ttf",
};
/// Where `tet studio` of `project` remembers the port it listened at; that of agent session `session`, in its folder.
const portFile = (project, session) => (session ? join(sessionFolder(project, session), "port") : join(project, ".tet", "studio-port"));

/// Where Studio's access token of `project`, or of its agent session, is kept, so that a page that was open goes on after `tet studio`
/// starts again (docs/tet.md#tet-studio-folder).
const tokenFile = (project, session) => (session ? join(sessionFolder(project, session), "token") : join(project, ".tet", "studio-token"));

/// The token kept for `project`, or a new one, which is then kept, readable by its owner alone. The folder is held by then: nobody else
/// makes one at the same time.
async function accessToken(project, session) {
  const file = tokenFile(project, session);
  const there = await lstat(file).catch(() => null);
  const kept = there?.isFile() ? (await readFile(file, "utf8").catch(() => "")).trim() : "";
  if (/^[0-9a-f]{48}$/.test(kept)) return kept;
  const token = randomBytes(24).toString("hex");
  await rm(file, { force: true });
  await mkdir(dirname(file), { recursive: true });
  await writeFile(file, token + "\n", { mode: 0o600, flag: "wx" });
  // All of `.tet/` is made anew or of this computer alone: an author's repository does not take it, and so not the token.
  await writeFile(join(project, ".tet", ".gitignore"), "*\n", { flag: "wx" }).catch(() => {});
  return token;
}

/// The port `tet studio` of `project` listens at unless told another (docs/tet.md#tet-studio-folder): the one it listened at last, else
/// one from 20000 to 29999 by the project's path, and the name of agent session `session`. The same port is the same origin for the
/// browser, which keeps the app's choices by it.
export async function projectPort(project, session) {
  const last = Number((await readFile(portFile(project, session), "utf8").catch(() => "")).trim());
  if (Number.isInteger(last) && last > 0 && last < 65536) return last;
  const path = await realpath(project).catch(() => resolve(project));
  return 20000 + (createHash("sha256").update(session ? path + "\0" + session : path).digest().readUInt32BE(0) % 10000);
}

/// Remembers the port that `tet studio` of `project`, or its agent session `session`, listens at, for the next time.
export async function keepPort(project, port, session) {
  await mkdir(dirname(portFile(project, session)), { recursive: true });
  await writeFile(portFile(project, session), port + "\n");
}

/// Studio at `/`, and the admin page at `/admin/` with its workspace and the root (docs/admin-internals.md#tet-studio-and-tet-root). `serial` gives the
/// serial ports, `{ SerialPort, list }` as the `serialport` package does, or a function that loads them; by default that package, loaded once USB is used. Without `studio`, only the admin page and
/// the root, at `address`. With `fallback`, a port that is taken gives way to the next free one. With `serialPort`, the root's board or
/// gateway is the device at that serial port, which is not looked for among the ports the system lists (docs/tet.md#tet-root-folder).
/// With `session`, its name, an agent session instead (docs/tet.md#agents-in-the-app): Studio, and a simulated game of its own in Node,
/// without the admin page or a root.
export async function serve(workspace, { port = 0, serial, studio = true, address = "127.0.0.1", fallback = false, serialPort = null, session = null } = {}) {
  const folder = session ? sessionFolder(workspace.root, session) : join(workspace.root, ".tet", "admin");
  // One process at a time has the folder's root, workspace and studio.json (docs/tet.md#one-tet-a-folder); an agent session's folder,
  // its game and session.json.
  const hold = await holdFolder(folder, { command: session ? `tet studio --session ${session}` : studio ? "tet studio" : "tet root" });
  const store = session ? null : new AdminStore(folder);
  const root = session ? null : new RootHost(folder, typeof serial === "function" ? serial : serial && (async () => serial), { port: serialPort });
  try {
    await root?.start();
  } catch (e) {
    await hold.release();
    throw e;
  }
  const simulated = session ? new SimulatedSession(workspace, folder) : null;
  const project = await projectId(workspace.root);
  const token = await accessToken(workspace.root, session);
  // The person's page, which takes an agent's requests when the agent acts on the person's session (docs/tet.md#agents-in-the-app).
  const channel = session ? null : new PageChannel();
  let origin,
    stopped,
    operation = false,
    closing = false;
  const server = createServer(async (req, res) => {
    res.setHeader("Cross-Origin-Opener-Policy", "same-origin");
    res.setHeader("Cross-Origin-Embedder-Policy", "require-corp");
    res.setHeader("X-Content-Type-Options", "nosniff");
    res.setHeader("Cache-Control", "no-store");
    // A page that waits for an agent's request, or watches an agent session, asks again soon: once closing, it asks on a new
    // connection, which is refused.
    if (closing) res.setHeader("Connection", "close");
    const json = (status, value) => {
      res.writeHead(status, { "Content-Type": "application/json" });
      res.end(JSON.stringify(value));
    };
    try {
      if (!trusted(req, address, server.address().port)) return json(403, { error: "Untrusted origin" });
      // The MCP server of a project says which: one whose studio.json is left from before, at a port that this one took since, acts
      // on nothing here (docs/tet.md#agents-in-the-app).
      if (req.headers["x-tet-project"] !== undefined && req.headers["x-tet-project"] !== project)
        return json(409, { error: "This tet serves another project at that address: start tet studio or tet root in this one" });
      const path = new URL(req.url, origin).pathname;
      // An agent session has simulated devices alone: no admin page, no root.
      if (simulated && (Object.hasOwn(adminLimits, path) || path === "/admin" || path.startsWith("/admin/")))
        return json(404, { error: "An agent session has simulated devices alone" });
      // The admin page asks as it asks the admin service: a header that no other site can send unasked.
      if (Object.hasOwn(adminLimits, path)) {
        if (req.method === "GET" && path === "/api/workspace")
          return json(...answer(await store.transact("op=list")));
        if (
          req.method !== "POST" ||
          req.headers["x-bricks-admin"] !== "1" ||
          req.headers["content-type"] !== "application/x-www-form-urlencoded"
        )
          return json(403, { error: "Not the admin page" });
        const chunks = [];
        let size = 0;
        for await (const chunk of req) {
          size += chunk.length;
          if (size > adminLimits[path]) return json(413, { error: "Request too large" });
          chunks.push(chunk);
        }
        const form = Buffer.concat(chunks).toString("utf8");
        if (path === "/api/workspace") return json(...answer(await store.transact(form)));
        if (path === "/api/root") {
          const { status, body } = await root.execute(form);
          return json(status, body);
        }
        const fields = Object.fromEntries(new URLSearchParams(form));
        if (fields.op === "device") return json(200, await root.device());
        if (fields.op === "use") {
          const { status, body } = await root.use(fields.as);
          return json(status, body);
        }
        if (fields.op === "forget") {
          const { status, body } = await root.forget();
          return json(status, body);
        }
        return json(404, { error: "Unknown operation" });
      }
      if (!studio && (path === "/" || path.startsWith("/api/tet/"))) {
        if (path !== "/") return json(404, { error: "Studio is not served here" });
        res.writeHead(302, { Location: "/admin/" });
        return res.end();
      }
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
        // An agent session's game: an agent's request, through the MCP server, and a page that watches it (docs/tet.md#agents-in-the-app).
        if (simulated && (path === "/api/tet/agent" || path.startsWith("/api/tet/session/"))) {
          try {
            if (path === "/api/tet/agent") return json(200, { result: await simulated.answer(String(input.method), input.args ?? {}) });
            if (path === "/api/tet/session/watch") return json(200, { ...simulated.watch(), name: session });
            if (path === "/api/tet/session/run")
              return json(200, input.again ? await simulated.again() : { result: await simulated.answer("run") });
            if (path === "/api/tet/session/call")
              return json(200, { result: await simulated.call(Number(input.run), String(input.method), input.args ?? []), speed: simulated.speed });
          } catch (e) {
            return json(409, { error: String(e.message ?? e) });
          }
        }
        // An agent's request for the person's page, through the MCP server; and the page that takes requests and answers them.
        if (channel && path === "/api/tet/agent") {
          try {
            return json(200, { result: await channel.ask(String(input.method), input.args ?? {}) });
          } catch (e) {
            return json(409, { error: String(e.message ?? e) });
          }
        }
        if (channel && path === "/api/tet/agent/next") {
          const gone = new AbortController();
          res.once("close", () => gone.abort());
          return json(200, (await channel.next(gone.signal, undefined, String(input.page ?? ""))) ?? {});
        }
        if (channel && path === "/api/tet/agent/answer")
          return json(channel.answer(input.id, input) ? 200 : 404, {});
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
      if (path === "/admin") {
        res.writeHead(301, { Location: "/admin/" });
        return res.end();
      }
      const [base, name] = path.startsWith("/admin/")
        ? [admin, path.slice("/admin".length).replace(/^\/?$/, "/index.html")]
        : studio
          ? [web, path === "/" ? "/index.html" : path]
          : [null];
      if (!base) return json(404, { error: "Studio is not served here" });
      const file = await realpath(resolve(base, "." + decodeURIComponent(name)));
      if (!file.startsWith(base + sep))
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
  const listen = (at) =>
    new Promise((resolve, reject) => {
      const failed = (e) => {
        server.off("listening", listened);
        reject(e);
      };
      const listened = () => {
        server.off("error", failed);
        resolve();
      };
      server.once("error", failed);
      server.once("listening", listened);
      server.listen(at, address);
    });
  for (let at = port; ; ++at)
    try {
      await listen(at);
      break;
    } catch (e) {
      if (!fallback || e.code !== "EADDRINUSE" || at >= Math.min(port + 100, 65535)) {
        await root?.close();
        simulated?.close();
        await hold.release();
        throw e;
      }
    }
  // Bound to every address, it says the one of this computer to itself.
  const said = address === "0.0.0.0" ? "127.0.0.1" : address === "::" ? "::1" : address;
  origin = "http://" + (said.includes(":") ? `[${said}]` : said) + ":" + server.address().port;
  await hold.say({ origin });
  await announce(workspace.root, { origin, token, studio, session });
  return {
    server,
    url: origin + "/#tet=" + token,
    admin: session ? null : origin + "/admin/",
    token,
    origin,
    root,
    // Once, however often it is asked.
    close: () => (stopped ??= (async () => {
      closing = true;
      simulated?.close();
      channel?.close();
      await withdraw(workspace.root, session);
      await new Promise((resolve, reject) => {
        server.close((e) => (e ? reject(e) : resolve()));
        server.closeIdleConnections();
      });
      await root?.close();
      await hold.release();
    })()),
  };
}

/// Whether `req` is for this server and from a page of its own, against DNS rebinding and other sites (docs/tet.md#tet-root-folder):
/// its Host names `port` at the address the server is bound to, at the address of this computer that the request came to, at
/// `localhost` if that is a loopback one, or at this computer's name (also with `.local`); an Origin, if it says one, is that Host's.
function trusted(req, address, port) {
  let host;
  try {
    host = new URL("http://" + req.headers.host);
  } catch {
    return false;
  }
  if (host.username || host.password || host.pathname !== "/" || host.search || host.hash || Number(host.port || 80) !== port) return false;
  const bracket = (ip) => (ip.includes(":") ? `[${ip}]` : ip);
  const local = (req.socket.localAddress ?? "").replace(/^::ffff:(?=\d+\.)/, "");
  const machine = hostname().toLowerCase();
  const names = [bracket(address), bracket(local), machine, machine + ".local"];
  if (/^127\.|^::1$/.test(local)) names.push("localhost");
  if (!names.includes(host.hostname)) return false;
  if (req.headers.origin === undefined) return true;
  try {
    return new URL(req.headers.origin).origin === host.origin;
  } catch {
    return false;
  }
}

/// A workspace's answer, as the admin service gives it.
const answer = (result) => [result.status, result];
