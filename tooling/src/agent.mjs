// Agents in the app (docs/tet.md#agents-in-the-app): `tet studio` passes what an agent asks to the page of the app it shows, which
// answers from the simulation that runs there; and the MCP server finds `tet studio` of its project and asks it, or its root.
import { readFile, rm, writeFile, mkdir } from "node:fs/promises";
import { join } from "node:path";

/// Where `tet studio` says where it is, for the MCP server of the same project.
export const studioFile = (project) => join(project, ".tet", "studio.json");

/// Writes `studio.json`, readable by its owner alone: it holds Studio's access token.
export async function announce(project, { origin, token, studio }) {
  await mkdir(join(project, ".tet"), { recursive: true });
  await writeFile(studioFile(project), JSON.stringify({ origin, token: studio ? token : null, pid: process.pid }) + "\n", { mode: 0o600 });
}

export const withdraw = (project) => rm(studioFile(project), { force: true });

/// The page's side of `tet studio`: the page asks for what to do and gets one request at a time, long-polled; what an agent asks
/// waits for the page's answer.
export class PageChannel {
  #waiting = [];  // Pages that asked, each a function that takes a request.
  #queue = [];    // Requests that no page took yet.
  #pending = new Map();
  #last = 0;
  #seen = 0;
  #closed = false;

  /// A page asks for its next request; null after `ms` without one, or once `signal` says the page went.
  next(signal, ms = 20000) {
    if (this.#closed) return Promise.resolve(null);
    this.#seen = Date.now();
    const request = this.#queue.shift();
    if (request) return Promise.resolve(request);
    return new Promise((resolve) => {
      const take = (value) => {
        clearTimeout(timer);
        signal?.removeEventListener("abort", gone);
        this.#waiting = this.#waiting.filter((one) => one !== take);
        this.#seen = Date.now();
        resolve(value);
      };
      const gone = () => take(null);
      const timer = setTimeout(gone, ms);
      signal?.addEventListener("abort", gone);
      this.#waiting.push(take);
    });
  }

  /// A page's answer to request `id`: `{ result }` or `{ error }`.
  answer(id, { result, error }) {
    const waiting = this.#pending.get(id);
    if (!waiting) return false;
    this.#pending.delete(id);
    clearTimeout(waiting.timer);
    if (error !== undefined) waiting.reject(Error(String(error)));
    else waiting.resolve(result);
    return true;
  }

  /// Whether a page asks now, or did a moment ago.
  get open() {
    return this.#waiting.length > 0 || Date.now() - this.#seen < 3000;
  }

  /// Asks the page `method` with `args`, and gives its answer, within `ms`.
  ask(method, args = {}, ms = 180000) {
    if (!this.open) return Promise.reject(Error("No page of the app is open: open the address that tet studio printed"));
    const id = ++this.#last;
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this.#pending.delete(id);
        this.#queue = this.#queue.filter((one) => one.id !== id);
        reject(Error("The app did not answer in time"));
      }, ms);
      this.#pending.set(id, { resolve, reject, timer });
      const request = { id, method, args }, take = this.#waiting[0];
      if (take) take(request);
      else this.#queue.push(request);
    });
  }

  close() {
    this.#closed = true;
    for (const take of this.#waiting.splice(0)) take(null);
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

/// The MCP server's way to `tet studio` of `project`: its root, and its page.
export function studioOf(project) {
  async function where() {
    let found;
    try {
      found = JSON.parse(await readFile(studioFile(project), "utf8"));
    } catch {
      throw Error("tet studio does not run for this project: start it (tet studio, in the project's folder), and open the app");
    }
    return found;
  }
  async function post(path, body, headers) {
    const { origin } = await where();
    let response;
    try {
      response = await fetch(origin + path, { method: "POST", headers, body });
    } catch {
      throw Error("tet studio does not answer: start it again (tet studio, in the project's folder)");
    }
    const value = await response.json().catch(() => ({}));
    return { status: response.status, value };
  }
  return {
    /// A form of the admin page's `/api/root`, to the root of `tet studio`: the parsed answer, or an error with what it said.
    async root(form) {
      const { status, value } = await post("/api/root", form, {
        "Content-Type": "application/x-www-form-urlencoded",
        "X-Bricks-Admin": "1",
      });
      if (status !== 200) throw Error(value.error ? value.error + (value.detail ? ": " + value.detail : "") : "The root answered " + status);
      return value;
    },
    /// Asks the app's page `method`: its answer, or an error.
    async page(method, args = {}) {
      const { token } = await where();
      if (!token) throw Error("This is tet root, without the app: start tet studio for the simulated devices");
      const { status, value } = await post("/api/tet/agent", JSON.stringify({ method, args }), {
        Authorization: "Bearer " + token,
        "Content-Type": "application/json",
      });
      if (status !== 200) throw Error(value.error ?? "tet studio answered " + status);
      return value.result;
    },
  };
}
