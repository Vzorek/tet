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
/// waits for the page's answer. Of several pages, one takes the requests, the first that asked, for as long as it stays: it asks again
/// within 3 seconds, or answers a request. Then the next that asks takes them.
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
    this.#seen.set(page, Date.now());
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

  /// A page's answer to request `id`: `{ result }` or `{ error }`.
  answer(id, { result, error }) {
    const waiting = this.#pending.get(id);
    if (!waiting) return false;
    this.#pending.delete(id);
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
      this.#pending.set(id, { resolve, reject, timer, page: undefined });
      const request = { id, method, args }, taker = this.#taker(), waiting = this.#waiting.find((one) => one.page === taker);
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
