// An agent session (docs/tet.md#agents-in-the-app): one simulated game of the project, of its own, in Node. Its engine runs in a
// process of its own (session-engine.mjs); time passes here, as the simulator's page lets it pass (studio/simulator/simulator.js);
// an agent asks it through the simulator's own agent (studio/simulator/agent.js), and a page of the app that opens the session
// watches it and plays along (`watch` in studio/simulator/simulator.js).
import { createHash } from "node:crypto";
import { mkdir, readFile, writeFile } from "node:fs/promises";
import { join } from "node:path";
import { confined, runProject } from "./operations.mjs";
import { scenarioValues } from "../dist/shared.mjs";

/// How long a step of the game may take before the simulation is stopped, as on the simulator's page.
const patienceMs = 10000;
/// What a page that watches may ask of the game, beside `play`, which only reads it there.
const watched = new Set(["play", "step", "execute", "ask", "takeOver", "move", "hold", "press", "present", "withdraw", "power", "log"]);

export class SimulatedSession {
  #workspace;
  #folder;
  #child = null;
  #calls = new Map();
  #last = 0;
  #view = null;      // The game as last seen, while one runs.
  #game = null;      // What a watching page needs of it: its name, buttons and scenario.
  #played = null;    // The build it plays, to play again: `{ name, hex, names, files, scenario }`.
  #kept = undefined; // What the next game takes up again (docs/app.md#setups-changed-in-prepare), kept in the session's folder.
  #ended = "";       // Why the game that ran stopped, if it did.
  #speed = 1;
  #owed = 0;
  #wall = 0;
  #playing = false;
  #busy = false;
  #timer;
  #agent;

  /// The session of `workspace`, which keeps what it keeps in `folder`.
  constructor(workspace, folder) {
    this.#workspace = workspace;
    this.#folder = folder;
    /// The number of the simulation that runs, counted from 1; 0 before the first.
    this.run = 0;
    this.#timer = setInterval(() => void this.#pass(), 50);
    this.#timer.unref?.();
  }

  /// What a page of the app that watches the session needs: the number of the simulation, the game, and why it ended, if it did.
  watch() {
    return { run: this.run, game: this.#game, ended: this.#ended || undefined };
  }

  /// An agent's request (the simulator tools of the MCP server): builds, runs, and the rest as the simulator's agent does it.
  async answer(method, args = {}) {
    if (method === "build") {
      const built = await this.#build();
      return { ok: built.ok, diagnostics: built.diagnostics, ...(built.error && { error: built.error }) };
    }
    if (method === "run") return this.#exclusive(async () => {
      const built = await this.#build();
      if (!built.ok) return { ok: false, diagnostics: built.diagnostics, ...(built.error && { error: built.error }) };
      const { project } = await this.#workspace.read();
      await this.#load({ name: project.name, hex: Buffer.from(built.packageBytes).toString("hex"), names: built.names, files: project.files,
        scenario: parsed(project.files["scenario.json"], built.metadata) });
      return this.#agent.state({});
    });
    // A device that the simulation does not have: a new simulation of the same game, with it.
    if (method === "add" && args.className !== undefined) return this.#exclusive(async () => {
      if (!this.#played || !this.#view) throw Error("No simulation runs: run one first (simulator_run)");
      const { name, className, x, y, player, values } = args;
      const scenario = this.#played.scenario;
      await this.#load({ ...this.#played, scenario: { ...scenario, devices: [...scenario.devices,
        { name, className, x, y, ...(player !== undefined && { player }), ...(values !== undefined && { values }) }] } });
      return this.#agent.state({});
    });
    if (!this.#view) throw Error(this.#ended || "No simulation runs: run one first (simulator_run)");
    if (!Object.hasOwn(this.#agent, method)) throw Error("The simulator cannot " + method);
    return this.#agent[method](args);
  }

  /// The same game again from the start, as the page's "Play it again from the start" asks.
  again() {
    return this.#exclusive(async () => {
      if (!this.#played) throw Error("No simulation ran yet: run one first");
      await this.#load(this.#played);
      return this.watch();
    });
  }

  /// A request of a page that watches simulation `run`: `method` with `args`, as the simulator's page asks its worker; `speed` gets and
  /// sets how fast time passes. `play` only reads the game: time passes here.
  async call(run, method, args = []) {
    if (run !== this.run) throw Error("The session plays another simulation now");
    if (method === "speed") {
      if (args[0] !== undefined) this.#setSpeed(Number(args[0]));
      return this.#speed;
    }
    if (!watched.has(method)) throw Error("The simulator cannot " + method);
    if (!this.#view) throw Error(this.#ended || "No simulation runs");
    if (method === "play") return this.#see(await this.#call("play", 0));
    const result = await this.#call(method, ...args);
    if (method === "execute" && result?.changed) await this.#keep();
    if (result && typeof result === "object" && Array.isArray(result.devices)) this.#see(result);
    return result;
  }

  get speed() {
    return this.#speed;
  }

  close() {
    clearInterval(this.#timer);
    this.#stop("The session stopped");
  }

  /// One of run, add and again at a time.
  async #exclusive(job) {
    if (this.#busy) throw Error("The session is busy: try again in a moment");
    this.#busy = true;
    try {
      return await job();
    } finally {
      this.#busy = false;
    }
  }

  async #build() {
    const { project } = await this.#workspace.read();
    try {
      return await runProject(project, { names: true });
    } catch (e) {
      return { ok: false, diagnostics: [], error: String(e.message ?? e) };
    }
  }

  /// Plays `game` anew: a new simulation, number `run`, which takes up what the one before kept.
  async #load(game) {
    this.#kept ??= await readFile(join(this.#folder, "kept.json"), "utf8").then(JSON.parse, () => null);
    // A new simulation's engine is a new process: what the one before left running goes with it.
    this.#stop("");
    const names = "TETNAMES1 " + createHash("sha256").update(Buffer.from(game.hex, "hex")).digest("hex") + "\n" + game.names;
    let loaded;
    try {
      loaded = await this.#ask("load", [{ ...game, names, kept: this.#kept }], 120000);
    } catch (e) {
      this.#stop(String(e.message ?? e));
      throw e;
    }
    if (loaded.problems) {
      this.#stop("");
      throw Error(["The game cannot be played yet", ...loaded.problems.map((p) => `${p.file ?? ""}:${p.line ?? ""} ${p.message}`)].join("\n"));
    }
    this.#played = game;
    this.#ended = "";
    this.#game = { name: game.name, buttons: loaded.buttons, scenario: game.scenario };
    this.#view = loaded.view;
    this.#owed = 0;
    this.#wall = performance.now();
    ++this.run;
    const field = game.scenario.field ?? { width: 80, height: 60 };
    const { simulatorAgent } = await import("../dist/web/simulator/agent.js");
    this.#agent = simulatorAgent({
      call: (method, ...args) => this.#call(method, ...args),
      view: () => this.#view,
      show: (next) => this.#see(next),
      field,
      speed: (next) => (next === undefined ? this.#speed : this.#setSpeed(next)),
    });
    await this.#keep();
  }

  #see(next) {
    this.#view = next;
    return next;
  }

  #setSpeed(next) {
    if (!(next > 0 && next <= 20)) throw Error("The speed is above 0, and at most 20");
    this.#speed = next;
    return next;
  }

  /// Keeps what the next game takes up again, in memory and in the session's folder.
  async #keep() {
    this.#kept = await this.#call("keep");
    await mkdir(this.#folder, { recursive: true });
    await writeFile(join(this.#folder, "kept.json"), JSON.stringify(this.#kept) + "\n");
  }

  /// Time passes in tenths of a second of the game, as on the simulator's page.
  async #pass() {
    if (!this.#view || this.#playing) return;
    const now = performance.now();
    this.#owed = Math.min(this.#owed + ((now - this.#wall) / 1000) * this.#speed, 0.2 * this.#speed);
    this.#wall = now;
    if (!this.#view.flowing) {
      this.#owed = 0;
      return;
    }
    const seconds = Math.floor(this.#owed * 10) / 10;
    if (seconds <= 0) return;
    this.#owed -= seconds;
    this.#playing = true;
    try {
      this.#see(await this.#call("play", seconds));
    } catch {
      // Said by the next request: the simulation stopped.
    } finally {
      this.#playing = false;
    }
  }

  #call(method, ...args) {
    return this.#ask(method, args);
  }

  /// Asks the engine `method` with `args`, starting it first if none runs; a step that takes longer than `ms` stops the simulation.
  #ask(method, args, ms = patienceMs) {
    if (!this.#child) {
      const child = confined("session-engine.mjs");
      child.on("message", ({ id, result, error }) => {
        const waiting = this.#calls.get(id);
        if (!waiting) return;
        this.#calls.delete(id);
        clearTimeout(waiting.timer);
        error !== undefined ? waiting.reject(Error(error)) : waiting.resolve(result);
      });
      // Without a game in view, it was loading one.
      child.on("exit", () => {
        if (this.#child === child) this.#stop(this.#view ? "The simulation stopped" : "The simulation's engine stopped while it loaded the game");
      });
      this.#child = child;
    }
    const child = this.#child;
    return new Promise((resolve, reject) => {
      const id = ++this.#last;
      const timer = setTimeout(() => {
        if (this.#child === child)
          this.#stop(`The simulation was stopped: for ${Math.round(ms / 1000)} seconds it did not answer. Does something in players.ts repeat without an end?`);
      }, ms);
      this.#calls.set(id, { resolve, reject, timer });
      child.send({ id, method, args });
    });
  }

  /// Stops the engine, and the game with it, saying `why` to whoever waits for it.
  #stop(why) {
    const child = this.#child;
    this.#child = null;
    if (this.#view && why) this.#ended = why;
    this.#view = null;
    child?.kill("SIGKILL");
    for (const { reject, timer } of this.#calls.values()) {
      clearTimeout(timer);
      reject(Error(why || "A new simulation began"));
    }
    this.#calls.clear();
  }
}

/// scenario.json, read, with the values the setup tool works out for its devices from the build's `metadata`, as `tet test` plays it
/// (docs/tutorial.md#scenariojson); a mistake in it names the file.
function parsed(text, metadata) {
  try {
    const scenario = JSON.parse(text);
    // One that cannot be played says why when it is loaded (scenarioMistakes).
    return Array.isArray(scenario?.devices) ? scenarioValues(metadata, scenario) : scenario;
  } catch (e) {
    throw Error(`scenario.json: ${e.message ?? e}`);
  }
}
