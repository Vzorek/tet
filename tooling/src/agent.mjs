// Agents in the app (docs/tet.md#agents-in-the-app): the MCP server's simulator tools act on an agent session, a `tet studio
// --session` of the project with a simulated game of its own, which it starts on first use; its real tools ask the root of the
// person's `tet studio` or `tet root`.
import { spawn } from "node:child_process";
import { readFile, readdir, rm, writeFile, mkdir } from "node:fs/promises";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

/// The agent session that the simulator tools act on unless told another.
export const agentSession = "agent";

/// Whether `name` can name an agent session: a folder of `.tet/sessions/`.
export const sessionName = (name) => typeof name === "string" && /^[a-z0-9][a-z0-9-]{0,31}$/.test(name);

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
  async function where() {
    try {
      return JSON.parse(await readFile(studioFile(project), "utf8"));
    } catch {
      throw Error("tet studio does not run for this project: start it (tet studio, in the project's folder)");
    }
  }
  return {
    /// A form of the admin page's `/api/root`, to the root of `tet studio`: the parsed answer, or an error with what it said.
    async root(form) {
      const { origin } = await where();
      let response;
      try {
        response = await fetch(origin + "/api/root", {
          method: "POST",
          headers: { "Content-Type": "application/x-www-form-urlencoded", "X-Bricks-Admin": "1" },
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

  /// Starts `tet studio --session name`, and gives what its `session.json` says once it listens.
  async function start(name) {
    const child = spawn(process.execPath, [cli, "studio", project, "--session", name, "--no-open"], { stdio: ["ignore", "pipe", "pipe"] });
    let err = "";
    child.stderr.on("data", (data) => (err += data));
    const listening = await new Promise((resolve) => {
      let out = "";
      const timer = setTimeout(() => resolve(false), 60000);
      child.stdout.on("data", (data) => {
        out += data;
        if (/^http:\S+$/m.test(out)) {
          clearTimeout(timer);
          resolve(true);
        }
      });
      child.once("exit", () => {
        clearTimeout(timer);
        resolve(false);
      });
    });
    if (!listening) {
      child.kill();
      throw Error(`The agent session ${name} did not start: ${err.trim() || "it said nothing"}`);
    }
    // It says nothing more; what it would say goes nowhere, and the MCP server may end without waiting for it.
    child.stdout.destroy();
    child.stderr.destroy();
    child.unref();
    started.set(name, child);
    const found = await alive(name);
    if (!found) throw Error(`The agent session ${name} did not say where it listens`);
    return found;
  }

  return {
    /// The agent session `which`, a name or a port; by default the agent's own. One by name that does not run is started; a port is
    /// one of a session that runs. The person's `tet studio` is not one.
    async session(which = agentSession) {
      if (typeof which === "number") {
        const names = await readdir(join(project, ".tet", "sessions")).catch(() => []);
        for (const name of names) {
          const found = sessionName(name) && (await alive(name));
          if (found && Number(new URL(found.origin).port) === which) return found;
        }
        const studio = await readFile(studioFile(project), "utf8").then(JSON.parse, () => null);
        if (studio && Number(new URL(studio.origin).port) === which)
          throw Error(`Port ${which} is the person's own tet studio: the simulator tools act on an agent session, by default the agent's own (leave session out)`);
        throw Error(`No agent session of this project listens at port ${which}`);
      }
      if (!sessionName(which))
        throw Error("A session is named with small letters, digits and -, up to 32 of them, or given by its port");
      const found = await alive(which);
      if (found) return found;
      if (!starting.has(which)) starting.set(which, start(which).finally(() => starting.delete(which)));
      return starting.get(which);
    },
    /// Asks agent session `found` the request `method` of its game, with `args`: its answer, or an error.
    async ask(found, method, args = {}) {
      let response;
      try {
        response = await fetch(found.origin + "/api/tet/agent", {
          method: "POST",
          headers: { Authorization: "Bearer " + found.token, "Content-Type": "application/json" },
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
