// The app (docs/app.md): one page with three modes on a switch at the top, Editor, Prepare and Play. The Editor is Studio's own;
// Prepare and Play are the admin page's own screens, in a frame, fed by the simulated root or by the real one, as the target says.
import type { buttonsOf } from "../simulator/game.js";
import { readBundle } from "../../admin/web/setups.js";
import { say } from "./words";

export type Mode = "editor" | "prepare" | "play";
export type Target = "simulated" | "real";

/** A game for the simulated devices, as the simulator's page takes it (studio/simulator/simulator.js). */
export interface SimulatedGame {
  name: string;
  hex: string;
  names: string;
  buttons: ReturnType<typeof buttonsOf>;
  scenario: unknown;
  players: string;
  lines: number[];
  /** The game's own setups, as `tet build` writes them: they stand in Prepare beside the scenario's, which is the one played. */
  setups?: unknown[];
  /** The number and name of the bundle's setup that the scenario is made of. */
  setup?: { number: number; name: string };
  /**
   * In an agent session, the simulation of the session that the page watches, number `run`: the simulator's page asks the session, with
   * Studio's access token, and runs no game of its own (docs/tet.md#agents-in-the-app).
   */
  session?: { token: string; run: number };
  /** The text of a bundle whose game this is, which its page opens once ready: what Prepare made of the project's game stays as it was. */
  bundle?: string;
}

/** A built game for the real root: the package as hex, its setups as `tet build` writes them, and its names table (docs/admin.md#names). */
export interface BuiltGame {
  artifact: string;
  setups: unknown[];
  names: string;
}

/** What the admin page offers the app that holds it (`tetPage` in admin/web/app.js). */
interface Page {
  run(game: BuiltGame): Promise<boolean>;
  gameSetups(setups: unknown[]): Promise<unknown>;
  openBundle(source: string, anchor?: HTMLElement, askedFirst?: boolean): Promise<boolean>;
  neededRevision(artifact: string): Promise<number | null>;
}

interface Options {
  editor: HTMLElement;
  stage: HTMLElement;
  empty: HTMLElement;
  /** Says that the target's page is not there yet, some seconds after it should be. */
  silent: HTMLElement;
  modes: HTMLElement;
  target: HTMLButtonElement;
  targetMenu: HTMLElement;
  /** Says something in the Editor's status line. */
  status(text: string, error?: boolean): void;
  /** The project, by which what the simulated devices were prepared with is kept. */
  project(): string;
  onChange(): void;
  /** The simulation could not be played, `place` the file and the word in it that say why; or a device's game in it stopped by itself. */
  trouble(what: { message: string; place?: { file: string; word: string } } | { name: string; className: string; deviceType: string; why: string }): void;
  /** The game again from the start, as the simulator's page asks, of a game that the page watches in an agent session. */
  again(): void;
}

/** The playing field of a simulation, in metres, as `studio/simulator/game.js` takes one without a field of its own. */
const field = { width: 80, height: 60 };

/**
 * A bundle's game for simulated devices (docs/app.md#bundles): the root, and the devices of its setup that was made ready, else of its
 * first, each of the class and with the values of its row, where the setup placed it on its map, else around the root. All are in
 * reach of each other, and play without players. Their setup is the bundle's, which the page then opens on them.
 */
export function bundleGame(bundle: ReturnType<typeof readBundle>, source: string): SimulatedGame {
  const setup = bundle.setups.find((one) => one.ready) ?? bundle.setups[0];
  const own = setup?.prepared ?? setup;
  const values = Object.fromEntries((own?.values ?? "").split(/\s+/).filter((word) => word.includes("=")).map((word) => {
    const [key, value] = word.split(/=(.*)/s);
    // A number, else a list of names, as the engine takes it.
    return [key, /^\d+$/.test(value) ? Number(value) : value.split(",")];
  }));
  // A manual row (`manual[=MIN-MAX] <class>`) names no device, nor does one by colour or marking name one device.
  const rows = (own?.devices ?? "").split("\n").map((line) => line.trim().split(/\s+/)).filter((words) => words[0] && !/^(manual|colour=|marking=)/.test(words[0]));
  const devices = rows.slice(0, 31).map(([first, ...rest], at) => {
    const className = rest[0] && !rest[0].includes("=") ? rest.shift() : undefined;
    const mac = first.startsWith("name=") ? undefined : first.toLowerCase();
    const place = setup?.places?.find((one) => one.device === mac);
    const own = Object.fromEntries(rest.map((word) => word.split("=")).filter(([, value]) => /^\d+$/.test(value ?? "")).map(([key, value]) => [key, Number(value)]));
    return {
      name: first.startsWith("name=") ? first.slice(5) : `${className ?? "device"} ${mac!.slice(-4)}`,
      ...(className && { className }),
      ...(mac ? { mac } : { identifier: first.slice(5) }),
      ...(Object.keys(own).length && { values: own }),
      x: place ? (place.x / 10000) * field.width : field.width / 2 + 8 * Math.cos(at),
      y: place ? (place.y / 10000) * field.height : field.height / 2 + 8 * Math.sin(at),
    };
  });
  return {
    name: own?.name ?? setup?.game ?? "bundle",
    hex: Array.from(bundle.game, (b) => b.toString(16).padStart(2, "0")).join(""),
    names: bundle.names,
    buttons: {},
    scenario: { seed: 1, duration: 86400000, field, range: 1000, values, devices: [{ name: "Root", className: "game", x: field.width / 2, y: field.height / 2 }, ...devices] },
    players: "",
    lines: [],
    ...(setup && { setup: { number: setup.number, name: own!.name! } }),
    bundle: source,
  };
}

const pageOf = (frame: HTMLIFrameElement | undefined) =>
  (frame?.contentWindow as (Window & { tetPage?: Page }) | null | undefined)?.tetPage;

/** Whether a frame's page is there and works: not the empty document it begins with, nor a page that still starts. */
const arrived = (frame: HTMLIFrameElement) => !!frame.contentDocument?.body?.hasAttribute("data-ready");
const hashOf = (mode: Mode) => (mode === "prepare" ? "#prepare" : "#map");
/** How long a page may take to come before the app says that it is not there. */
const patienceMs = 15000;

/** What an agent may do on the simulated devices (`tetSimulator.agent`, studio/simulator/agent.js): each method takes its arguments in one object. */
export type SimulatorAgent = Record<string, (args: Record<string, unknown>) => Promise<unknown>>;

export function mountApp(options: Options) {
  const base = new URL(import.meta.env.BASE_URL, location.href);
  const asked = new URLSearchParams(location.search).get("open");
  let mode: Mode = asked === "editor" || asked === "play" ? asked : "prepare",
    target: Target = localStorage.getItem("tet-app-target") === "real" ? "real" : "simulated",
    simulated: HTMLIFrameElement | undefined,
    real: HTMLIFrameElement | undefined,
    game: SimulatedGame | undefined,
    /** The setups of the newest build, until the real root's page has them. */
    setups: unknown[] | undefined,
    /** Whether a page that says which mode it is in may still choose where the app opens. */
    opening = !asked,
    /** Whether real devices can be reached from here: the admin page is beside the app (`tet studio`, the site). */
    reachable: Promise<boolean> = fetch(new URL("admin/index.html", base))
      .then(async (reply) => reply.ok && (await reply.text()).includes('id="tools"'))
      .catch(() => false);

  /**
   * The mode chosen while a frame's page loads: the page is told once it says its first, as Firefox gives up loading a frame whose
   * address is touched before it has its document (docs/app.md).
   */
  const chosen = new WeakMap<HTMLIFrameElement, Mode>();
  const frameOf = (which: Target) => (which === "real" ? real : simulated);
  const keptKey = () => "tet-simulated-" + options.project();
  const kept = () => {
    try {
      return JSON.parse(localStorage.getItem(keptKey()) ?? "null");
    } catch {
      return null;
    }
  };

  function show() {
    const opened = mode === "editor" && options.editor.hidden;
    document.body.dataset.mode = mode;
    options.editor.hidden = mode !== "editor";
    // The editor measures itself anew once it is seen.
    if (opened) requestAnimationFrame(() => dispatchEvent(new Event("resize")));
    options.stage.hidden = mode === "editor";
    for (const button of options.modes.querySelectorAll<HTMLButtonElement>("[data-mode]")) {
      const here = button.dataset.mode === mode;
      button.setAttribute("aria-checked", String(here));
      button.querySelector("span")!.hidden = !here;
    }
    if (simulated) simulated.hidden = target !== "simulated";
    if (real) real.hidden = target !== "real";
    options.empty.hidden = !!frameOf(target);
    options.target.dataset.target = target;
    options.target.title = options.target.getAttribute("aria-label")!.replace(/:.*/, "") + ": " + label(target);
    for (const item of options.targetMenu.querySelectorAll<HTMLButtonElement>("[data-target]"))
      item.setAttribute("aria-checked", String(item.dataset.target === target));
    options.onChange();
  }
  const label = (which: Target) =>
    options.targetMenu.querySelector(`[data-target=${which}] span`)!.textContent!;

  /** Shows a mode; Prepare and Play are the target's page's own, which is told. */
  function setMode(next: Mode) {
    opening = false;
    mode = next;
    const page = frameOf(target);
    if (next !== "editor" && page) tell(page, next);
    show();
  }
  function tell(page: HTMLIFrameElement, next: Mode) {
    if (!arrived(page)) chosen.set(page, next);
    else if (page.contentWindow!.location.hash !== hashOf(next)) page.contentWindow!.location.hash = hashOf(next);
  }

  /** The page that says which mode it shows: the app follows it, unless it shows the Editor. */
  addEventListener("message", ({ data, origin, source }) => {
    if (origin !== location.origin) return;
    const from = source === simulated?.contentWindow ? "simulated" : source === real?.contentWindow ? "real" : null;
    if (!from) return;
    const page = frameOf(from)!, wanted = chosen.get(page);
    if (data?.type === "tet-page-mode" && wanted) {
      chosen.delete(page);
      // It answers with the mode it then shows.
      if (wanted !== data.mode) return tell(page, wanted);
    }
    if (data?.type === "tet-page-mode" && from === target && (mode !== "editor" || opening)) {
      mode = data.mode === "play" ? "play" : "prepare";
      opening = false;
      show();
    }
    if (from !== "simulated") return;
    // A bundle's game starts from its own setup, and leaves what Prepare made of the project's game as it was.
    if (data?.type === "tet-simulator-ready")
      simulated!.contentWindow!.postMessage({ type: "tet-simulated-game", game: { ...game, bundle: undefined, kept: game?.bundle ? null : kept() } },
        location.origin);
    if (data?.type === "tet-simulator-kept" && !game?.bundle)
      try {
        localStorage.setItem(keptKey(), JSON.stringify(data.kept));
      } catch {
        /* Not kept: the next game starts from the scenario alone. */
      }
    if (data?.type === "tet-simulator-again" && game) {
      if (game.session) options.again();
      else simulate(game);
    }
    if (data?.type === "tet-simulator-stopped")
      options.trouble({ name: data.name, className: data.className, deviceType: data.deviceType, why: data.why });
    if (data?.type === "tet-simulator-failed") {
      simulated?.remove();
      simulated = undefined;
      options.status(data.message ?? "", true);
      options.trouble({ message: data.message ?? "", place: data.place });
      if (target === "simulated") setMode("editor");
      else show();
    }
  });

  function frame(id: string, src: string) {
    const item = document.createElement("iframe");
    item.id = id;
    item.className = "page";
    item.src = new URL(src, base).href;
    item.dataset.since = String(Date.now());
    options.stage.append(item);
    return item;
  }

  /** The real root's page, made once: it keeps the root while the app shows something else. */
  async function realPage() {
    if (!real) {
      real = frame("real-devices", "admin/?app");
      show();
    }
    for (let i = 0; i < 600 && !arrived(real); ++i)
      await new Promise((done) => setTimeout(done, 100));
    return pageOf(real);
  }

  async function setTarget(next: Target) {
    if (next === "real" && !(await reachable)) {
      options.status(options.targetMenu.querySelector<HTMLElement>("[data-target=real]")!.title, true);
      return;
    }
    target = next;
    localStorage.setItem("tet-app-target", next);
    if (next === "real") void realPage().then(giveSetups);
    const page = frameOf(next);
    // A page that still loads opens where it would by itself: only its mode was not chosen, the target was.
    if (mode !== "editor" && (!page || arrived(page))) setMode(mode);
    else show();
  }
  setInterval(() => {
    const page = frameOf(target);
    options.silent.hidden = !page || arrived(page) || Date.now() - Number(page.dataset.since) < patienceMs;
  }, 1000);

  for (const button of options.modes.querySelectorAll<HTMLButtonElement>("[data-mode]"))
    button.onclick = () => setMode(button.dataset.mode as Mode);
  options.modes.onkeydown = (event) => {
    const all = [...options.modes.querySelectorAll<HTMLButtonElement>("[data-mode]")], at = all.findIndex((b) => b.dataset.mode === mode);
    const step = { ArrowRight: 1, ArrowDown: 1, ArrowLeft: -1, ArrowUp: -1 }[event.key];
    if (!step) return;
    event.preventDefault();
    const next = all[(at + step + all.length) % all.length];
    next.focus();
    setMode(next.dataset.mode as Mode);
  };
  const closeMenu = () => {
    options.targetMenu.hidden = true;
    options.target.setAttribute("aria-expanded", "false");
  };
  options.target.onclick = () => {
    const open = options.targetMenu.hidden;
    options.targetMenu.hidden = !open;
    options.target.setAttribute("aria-expanded", String(open));
    if (open) options.targetMenu.querySelector<HTMLButtonElement>(`[data-target=${target}]`)?.focus();
  };
  for (const item of options.targetMenu.querySelectorAll<HTMLButtonElement>("[data-target]"))
    item.onclick = () => {
      closeMenu();
      void setTarget(item.dataset.target as Target);
    };
  options.targetMenu.onkeydown = (event) => {
    if (event.key === "Escape") {
      closeMenu();
      options.target.focus();
    }
  };
  addEventListener("pointerdown", (event) => {
    if (!options.targetMenu.hidden && !options.targetMenu.contains(event.target as Node) && !options.target.contains(event.target as Node))
      closeMenu();
  });
  void reachable.then((yes) => {
    const item = options.targetMenu.querySelector<HTMLButtonElement>("[data-target=real]")!;
    item.disabled = !yes;
    if (!yes && target === "real") target = "simulated";
    if (target === "real") void realPage();
    show();
  });
  show();

  /**
   * Plays a built game on simulated devices, with simulated players: the simulated root makes it ready and starts it. A game of an agent
   * session is the session's: the page watches it.
   */
  function simulate(next: SimulatedGame) {
    game = next;
    simulated?.remove();
    // It opens in its mode by its address.
    const opens = next.bundle ? "prepare" : "play";
    simulated = frame("played", "simulator/index.html?mode=service&app" + (next.session ? "&watch" : "") + (target === "simulated" ? hashOf(opens) : ""));
    simulated.title = next.name;
    if (target === "simulated") setMode(opens);
    else show();
    if (next.bundle) void openOn(simulated, next.bundle);
  }

  /** Opens a bundle on the simulation in `frame` once its page is ready, as agreed already: in Prepare, as the page does. */
  async function openOn(frame: HTMLIFrameElement, source: string) {
    for (let i = 0; i < 600 && frame === simulated && !(arrived(frame) && pageOf(frame)); ++i)
      await new Promise((done) => setTimeout(done, 100));
    const page = pageOf(frame);
    if (frame !== simulated || !page) return;
    if (target === "simulated") setMode("prepare");
    await page.openBundle(source, undefined, true);
  }

  /** Gives the real root's page the newest build's setups, once, if it is open and the target. */
  async function giveSetups() {
    const page = target === "real" && real && pageOf(real);
    if (!page || !setups) return;
    const given = setups;
    setups = undefined;
    await page.gameSetups(given);
  }

  return {
    /** Shows the bar again, as its words changed. */
    refresh: show,
    mode: () => mode,
    target: () => target,
    setMode,
    setTarget,
    simulate,
    /** The game the simulated devices play, as `simulate` took it. */
    game: () => game,
    /**
     * The simulation's agent, once its page is ready: undefined without a simulation, and once one failed to load. Waits up to `ms` for
     * one that loads.
     */
    async simulator(ms = 0): Promise<SimulatorAgent | undefined> {
      for (const end = Date.now() + ms; ; await new Promise((done) => setTimeout(done, 100))) {
        const agent = (simulated?.contentWindow as (Window & { tetSimulator?: { agent?: SimulatorAgent } }) | null | undefined)
          ?.tetSimulator?.agent;
        if (agent || !simulated || Date.now() >= end) return agent;
      }
    },
    /** Runs a built game on the real root: the page installs it, makes it ready and starts a test session (docs/app.md#build-and-run). */
    async run(built: BuiltGame) {
      const page = await realPage();
      if (!page) throw new Error("The admin page did not open.");
      if (mode === "editor") setMode("prepare");
      setups = undefined; // The page takes the build's setups with it.
      if (await page.run(built)) setMode("play");
    },
    /**
     * The revision that a built package, as hex, needs for the real root to play it, or null if it plays as it is or there is no root
     * (docs/app.md#build-and-run).
     */
    async neededRevision(artifact: string) {
      const page = await realPage();
      return page ? page.neededRevision(artifact) : null;
    },
    /**
     * Opens a bundle on the target (docs/app.md#bundles). Real devices: the root's page asks, installs its game, takes its setups and
     * makes ready those that were, in Prepare. Simulated devices: after a question, they play the bundle's game in place of the project's,
     * with the devices of its setup, and its page opens the bundle on them. Returns whether it was opened, or is being opened.
     */
    async openBundle(source: string) {
      if (target === "simulated") {
        const bundle = readBundle(source);
        if (game?.session) throw new Error("An agent session plays its own game: open the bundle in your own page.");
        if (!confirm(say("bundleQ", { game: bundle.setups[0]?.game ?? "?" }))) return false;
        simulate(bundleGame(bundle, source));
        return true;
      }
      const page = await realPage();
      if (!page) throw new Error("The admin page did not open.");
      setMode("prepare");
      return page.openBundle(source);
    },
    /**
     * Takes the game's setups, as a build made them, for the real root's page: it gets them now if it is open and real devices are the target,
     * else once they are. A setup changed in the Editor drops Prepare's patch. `give` false keeps them for then even so: an agent's build
     * changes nothing on the real root.
     */
    async built(next: unknown[], give = true) {
      setups = next;
      if (give) await giveSetups();
    },
    /** Forgets the simulated devices, as another project opens. */
    close() {
      simulated?.remove();
      simulated = undefined;
      game = undefined;
      show();
    },
  };
}
