// Agents in the app (docs/tet.md#agents-in-the-app): the MCP server's simulator tools act on an agent session, a `tet studio
// --session` of the project with a simulated game of its own, which it starts on first use, or, when told to, on the simulation of
// the person's own page, which `tet studio` passes their requests to; its real tools ask the root of the person's `tet studio` or
// `tet root`.
import { spawn } from "node:child_process";
import { createHash } from "node:crypto";
import { open, readFile, readdir, realpath, rm, writeFile, mkdir } from "node:fs/promises";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

/// The agent session that the simulator tools act on unless told another.
export const agentSession = "agent";

/// What the simulator tools call the person's own `tet studio`, which they act on only when told to.
export const personSession = "person";

/// Whether `name` can name an agent session: a folder of `.tet/sessions/`; not the person's, nor digits alone, which are a port.
export const sessionName = (name) => typeof name === "string" && name !== personSession && /^(?!\d+$)[a-z0-9][a-z0-9-]{0,31}$/.test(name);

/// What `tet studio`, `tet root` and an agent session of `project` know their project by, and the MCP server of the same project asks
/// for (`X-Tet-Project`), so that what it finds at a port that another project's `tet` took since does not act there: its folder's
/// path, hashed.
export const projectId = async (project) =>
  createHash("sha256").update(await realpath(project).catch(() => project)).digest("hex").slice(0, 32);

/// The folder of agent session `name` of `project`: its lock, its port, `session.json` and what its game keeps.
export const sessionFolder = (project, name) => join(project, ".tet", "sessions", name);

/// Where `tet studio` says where it is, for the MCP server of the same project; an agent session, in its folder.
export const studioFile = (project, session) => (session ? join(sessionFolder(project, session), "session.json") : join(project, ".tet", "studio.json"));

/// Writes `studio.json`, or an agent session's `session.json`, readable by its owner alone: it holds Studio's access token.
export async function announce(project, { origin, token, studio, session = null }) {
  const file = studioFile(project, session);
  await mkdir(dirname(file), { recursive: true });
  await writeFile(file, JSON.stringify({ origin, token: studio ? token : null, pid: process.pid, ...(session && { session }) }) + "\n", { mode: 0o600 });
}

export const withdraw = (project, session) => rm(studioFile(project, session), { force: true });

/// The page's side of the person's `tet studio`, for an agent that acts on the person's session: the page asks for what to do and gets one request at a time, long-polled; what an agent asks
/// waits for the page's answer. Of several pages, one takes the requests, the first that asked, for as long as it stays: it asks again
/// within 3 seconds, or answers a request. Then the next that asks takes them. A request that a page took is never lost with it: a page
/// that reloads asks again, under a new name, and what it had yet to answer goes back to the queue, at once (`#lost`).
export class PageChannel {
  #waiting = [];  // Pages that asked, each `{ page, take }`, `take` a function that takes a request.
  #queue = [];    // Requests that no page took yet.
  #pending = new Map();
  #seen = new Map(); // By page, when it last asked or answered.
  #busy = new Map(); // By page, how many requests it has yet to answer.
  #holder = null;    // The page that takes the requests.
  #last = 0;
  #closed = false;

  /// Whether `page` is there: it waits for a request, answers one, or asked a moment ago.
  #there(page) {
    return this.#waiting.some((one) => one.page === page) || (this.#busy.get(page) ?? 0) > 0 || Date.now() - (this.#seen.get(page) ?? 0) < 3000;
  }

  /// The page that takes the requests: the one that does, while it is there, else the first of the others that is.
  #taker() {
    if (this.#holder === null || !this.#there(this.#holder)) this.#holder = [...this.#seen.keys()].find((page) => this.#there(page)) ?? null;
    for (const page of this.#seen.keys()) if (page !== this.#holder && !this.#there(page)) this.#seen.delete(page);
    return this.#holder;
  }

  /// Gives `request` to `page`, which is to answer it.
  #give(page, request) {
    this.#busy.set(page, (this.#busy.get(page) ?? 0) + 1);
    this.#pending.get(request.id).page = page;
  }

  /// Page `page` asks for its next request; null after `ms` without one, or once `signal` says the page went.
  next(signal, ms = 20000, page = "") {
    if (this.#closed) return Promise.resolve(null);
    // A page asks again only once it has answered what it took: what it has yet to answer, it lost, as a page that reloads does.
    if ((this.#busy.get(page) ?? 0) > 0) this.#lost(page);
    // A page that asks for the first time while the one that takes the requests holds some it has not answered, and has not asked
    // since, is that one reloaded, under a new name (each load of the app names itself anew): what it held goes to the next.
    else if (!this.#seen.has(page) && this.#holder !== null && this.#holder !== page && (this.#busy.get(this.#holder) ?? 0) > 0)
      this.#lost(this.#holder, true);
    this.#seen.set(page, Date.now());
    this.#serve();
    if (this.#taker() === page && this.#queue.length) {
      const request = this.#queue.shift();
      this.#give(page, request);
      return Promise.resolve(request);
    }
    return new Promise((resolve) => {
      const one = {
        page,
        take: (value) => {
          clearTimeout(timer);
          signal?.removeEventListener("abort", gone);
          this.#waiting = this.#waiting.filter((other) => other !== one);
          this.#seen.set(page, Date.now());
          if (value) this.#give(page, value);
          resolve(value);
        },
      };
      const gone = () => one.take(null);
      const timer = setTimeout(gone, ms);
      signal?.addEventListener("abort", gone);
      this.#waiting.push(one);
    });
  }

  /// The requests that `page` took and has yet to answer go back to the front of the queue, for the page that takes the requests now;
  /// with `gone`, the page is gone too.
  #lost(page, gone = false) {
    const requests = [...this.#pending.values()].filter((one) => one.page === page).map((one) => ((one.page = undefined), one.request));
    this.#queue.unshift(...requests.sort((a, b) => a.id - b.id));
    this.#busy.delete(page);
    if (gone) this.#seen.delete(page);
  }

  /// A page's answer to request `id`: `{ result }` or `{ error }`.
  answer(id, { result, error }) {
    const waiting = this.#pending.get(id);
    if (!waiting) return false;
    this.#pending.delete(id);
    this.#queue = this.#queue.filter((one) => one.id !== id);
    clearTimeout(waiting.timer);
    this.#done(waiting.page);
    if (error !== undefined) waiting.reject(Error(String(error)));
    else waiting.resolve(result);
    return true;
  }

  /// Page `page` has one request fewer to answer.
  #done(page) {
    if (page === undefined) return;
    this.#seen.set(page, Date.now());
    const left = (this.#busy.get(page) ?? 1) - 1;
    if (left > 0) this.#busy.set(page, left);
    else this.#busy.delete(page);
  }

  /// Whether a page asks now, or did a moment ago.
  get open() {
    return this.#taker() !== null;
  }

  /// Asks the page `method` with `args`, and gives its answer, within `ms`.
  ask(method, args = {}, ms = 180000) {
    if (!this.open) return Promise.reject(Error("No page of the app is open: open the address that tet studio printed"));
    const id = ++this.#last;
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        const { page } = this.#pending.get(id) ?? {};
        this.#pending.delete(id);
        this.#done(page);
        this.#queue = this.#queue.filter((one) => one.id !== id);
        reject(Error("The app did not answer in time"));
      }, ms);
      const request = { id, method, args }, taker = this.#taker(), waiting = this.#waiting.find((one) => one.page === taker);
      this.#pending.set(id, { resolve, reject, timer, page: undefined, request });
      if (waiting) waiting.take(request);
      else {
        this.#queue.push(request);
        // The page that took the requests may be gone by then: another that waits takes it.
        setTimeout(() => this.#serve(), 3100).unref?.();
      }
    });
  }

  /// Gives what waits in the queue to the page that takes the requests, if it waits.
  #serve() {
    const taker = this.#taker();
    while (this.#queue.length) {
      const waiting = this.#waiting.find((one) => one.page === taker);
      if (!waiting) return;
      waiting.take(this.#queue.shift());
    }
  }

  close() {
    this.#closed = true;
    for (const { take } of this.#waiting.splice(0)) take(null);
    for (const [id] of this.#pending) this.answer(id, { error: "tet studio stopped" });
  }
}

/// What the root knows, by `ask(form)`, which gives its answer or throws: its status and devices, and with a full root its live view,
/// shared values and parameters; what it refuses is left out, with why. With `log`, the encounters after number `since` instead.
/// The same as `rootView` in studio/simulator/agent.js, for the simulated root.
export async function rootView(ask, { since = 0, log = false } = {}) {
  const out = {}, refused = {};
  for (const op of log ? ["status", "live"] : ["status", "devices", "live", "shared", "params"]) {
    try {
      const answer = await ask(new URLSearchParams(op === "live" ? { op, since: String(since) } : { op }).toString());
      if (op === "status") out.observed = answer.observed;
      else if (op === "live") {
        const { observed: _, encounters, ...live } = answer;
        Object.assign(out, log ? { encounters } : { live, encounters: encounters && { oldest: encounters.oldest, newest: encounters.newest } });
      } else out[op] = answer[op];
    } catch (e) {
      refused[op] = String(e.message ?? e);
    }
  }
  if (Object.keys(refused).length) out.refused = refused;
  return out;
}

/// The MCP server's way to the root of the person's `tet studio` or `tet root` of `project`.
export function studioOf(project) {
  const stopped = "tet studio does not run for this project: start it (tet studio, in the project's folder)";
  /// What `.tet/studio.json` says, while the process that wrote it runs. Each request names the project too, as a `tet` that serves
  /// another one now at that port refuses it (`X-Tet-Project`).
  async function where() {
    let found;
    try {
      found = JSON.parse(await readFile(studioFile(project), "utf8"));
    } catch {
      throw Error(stopped);
    }
    if (!running(found.pid)) throw Error(stopped);
    return { ...found, project: await projectId(project) };
  }
  return {
    where,
    /// Asks the person's page of the app `method`: its answer, or an error.
    async page(method, args = {}) {
      const { origin, token, project: id } = await where();
      if (!token) throw Error("This is tet root, without the app: the person's session has no simulated devices");
      let response;
      try {
        response = await fetch(origin + "/api/tet/agent", {
          method: "POST",
          headers: { Authorization: "Bearer " + token, "Content-Type": "application/json", "X-Tet-Project": id },
          body: JSON.stringify({ method, args }),
        });
      } catch {
        throw Error("tet studio does not answer: start it again (tet studio, in the project's folder)");
      }
      const value = await response.json().catch(() => ({}));
      if (response.status !== 200) throw Error(value.error ?? "tet studio answered " + response.status);
      return value.result;
    },
    /// A form of the admin page's `/api/root`, to the root of `tet studio`: the parsed answer, or an error with what it said.
    async root(form) {
      const { origin, project: id } = await where();
      let response;
      try {
        response = await fetch(origin + "/api/root", {
          method: "POST",
          headers: { "Content-Type": "application/x-www-form-urlencoded", "X-Bricks-Admin": "1", "X-Tet-Project": id },
          body: form,
        });
      } catch {
        throw Error("tet studio does not answer: start it again (tet studio, in the project's folder)");
      }
      const value = await response.json().catch(() => ({}));
      if (response.status !== 200)
        throw Error(value.error ? value.error + (value.detail ? ": " + value.detail : "") : "The root answered " + response.status);
      return value;
    },
  };
}

/// Whether process `pid` runs.
function running(pid) {
  try {
    process.kill(pid, 0);
    return true;
  } catch (e) {
    return e.code === "EPERM";
  }
}

/// The MCP server's way to the agent sessions of `project` (docs/tet.md#agents-in-the-app). `session(which)` finds one, by its name or
/// its port, and starts one by its name if none runs; `ask(found, method, args)` asks its game. The sessions it started stop with
/// `close()`, as the MCP server stops.
export function sessionsOf(project) {
  const person = studioOf(project);
  const cli = fileURLToPath(new URL("cli.mjs", import.meta.url));
  const started = new Map(); // By name, the processes of the sessions it started.
  const starting = new Map(); // By name, the start of one under way.

  /// What `session.json` of session `name` says, while its process runs; else null.
  async function alive(name) {
    try {
      const found = JSON.parse(await readFile(studioFile(project, name), "utf8"));
      return running(found.pid) ? { ...found, name, url: found.origin + "/#tet=" + found.token } : null;
    } catch {
      return null;
    }
  }

  /// Starts `tet studio --session name`, and gives what its `session.json` says once it listens. What it says goes to `log` in its
  /// folder, which outlives this server: a pipe to this one would end with it, or once read no more, and the session with its next
  /// line. If another server started the same session meanwhile, which then holds its folder, that one is it.
  async function start(name) {
    const folder = sessionFolder(project, name), path = join(folder, "log");
    await mkdir(folder, { recursive: true });
    // Appended to, as a session that another server started may write to it still.
    const log = await open(path, "a", 0o600), from = (await log.stat()).size;
    let child, exited = false;
    try {
      child = spawn(process.execPath, [cli, "studio", project, "--session", name, "--no-open"], { stdio: ["ignore", log.fd, log.fd] });
    } finally {
      await log.close();
    }
    child.once("exit", () => (exited = true));
    for (const end = Date.now() + 60000; Date.now() < end; await new Promise((resolve) => setTimeout(resolve, 100))) {
      const found = await alive(name);
      if (found && found.pid === child.pid) {
        child.unref();
        started.set(name, child);
        return found;
      }
      if (found && exited) return found;
      if (exited && !running(await readFile(join(folder, "tet.lock"), "utf8").then((text) => JSON.parse(text).pid, () => 0))) break;
    }
    child.kill();
    const said = (await readFile(path).catch(() => Buffer.alloc(0))).subarray(from).toString("utf8").trim();
    throw Error(`The agent session ${name} did not start: ${said || "it said nothing"}`);
  }

  return {
    /// The agent session `which`, a name or a port; by default the agent's own. One by name that does not run is started; a port is
    /// one of a session that runs. `person`, or the port of the person's `tet studio`, is the person's own session.
    async session(which = agentSession) {
      const personal = async () => {
        const found = await person.where();
        return { ...found, name: personSession, person: true, url: found.origin + "/#tet=" + found.token };
      };
      if (which === personSession) return personal();
      // A port, also as digits in a text, as a name is never digits alone.
      if (typeof which === "string" && /^\d{1,5}$/.test(which)) which = Number(which);
      if (typeof which === "number") {
        const names = await readdir(join(project, ".tet", "sessions")).catch(() => []);
        for (const name of names) {
          const found = sessionName(name) && (await alive(name));
          if (found && Number(new URL(found.origin).port) === which) return found;
        }
        const studio = await readFile(studioFile(project), "utf8").then(JSON.parse, () => null);
        if (studio && Number(new URL(studio.origin).port) === which) return personal();
        throw Error(`No agent session of this project listens at port ${which}`);
      }
      if (!sessionName(which))
        throw Error(`A session is named with small letters, digits and -, up to 32 of them, not digits alone, or given by its port; "${personSession}" is the person's own`);
      const found = await alive(which);
      if (found) return found;
      if (!starting.has(which)) starting.set(which, start(which).finally(() => starting.delete(which)));
      return starting.get(which);
    },
    /// Asks agent session `found` the request `method` of its game, with `args`: its answer, or an error.
    async ask(found, method, args = {}) {
      if (found.person) return person.page(method, args);
      let response;
      try {
        response = await fetch(found.origin + "/api/tet/agent", {
          method: "POST",
          headers: { Authorization: "Bearer " + found.token, "Content-Type": "application/json", "X-Tet-Project": await projectId(project) },
          body: JSON.stringify({ method, args }),
        });
      } catch {
        throw Error(`The agent session ${found.name} does not answer`);
      }
      const value = await response.json().catch(() => ({}));
      if (response.status !== 200) throw Error(value.error ?? `The agent session answered ${response.status}`);
      return value.result;
    },
    /// Stops the sessions that this started.
    close() {
      for (const child of started.values()) child.kill();
      started.clear();
    },
  };
}
