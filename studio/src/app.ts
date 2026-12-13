// The app (docs/app.md): one page with three modes on a switch at the top, Editor, Prepare and Play. The Editor is Studio's own;
// Prepare and Play are the admin page's own screens, in a frame, fed by the simulated root or by the real one, as the target says.
import type { buttonsOf } from "../simulator/game.js";
import { readBundle } from "../../admin/web/setups.js";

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
  /**
   * In an agent session, the simulation of the session that the page watches, number `run`: the simulator's page asks the session, with
   * Studio's access token, and runs no game of its own (docs/tet.md#agents-in-the-app).
   */
  session?: { token: string; run: number };
}

/** A built game for the real root: the package as hex, and its setups as `tet build` writes them. */
export interface BuiltGame {
  artifact: string;
  setups: unknown[];
}

/** What the admin page offers the app that holds it (`tetPage` in admin/web/app.js). */
interface Page {
  run(game: BuiltGame): Promise<boolean>;
  gameSetups(setups: unknown[]): Promise<unknown>;
  openBundle(source: string): Promise<boolean>;
  neededRevision(artifact: string): Promise<number | null>;
}

interface Options {
  editor: HTMLElement;
  stage: HTMLElement;
  empty: HTMLElement;
  modes: HTMLElement;
  target: HTMLButtonElement;
  targetMenu: HTMLElement;
  /** Says something in the Editor's status line. */
  status(text: string, error?: boolean): void;
  /** The project, by which what the simulated devices were prepared with is kept. */
  project(): string;
  onChange(): void;
  /** The game again from the start, as the simulator's page asks, of a game that the page watches in an agent session. */
  again(): void;
}

const pageOf = (frame: HTMLIFrameElement | undefined) =>
  (frame?.contentWindow as (Window & { tetPage?: Page }) | null | undefined)?.tetPage;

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

  const frameOf = (which: Target) => (which === "real" ? real : simulated);
  /** A bundle opened on simulated devices while none ran, kept for the project until a simulation runs (docs/app.md#bundles). */
  const bundleKey = () => "tet-simulated-bundle-" + options.project();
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
    const page = frameOf(target)?.contentWindow;
    if (next !== "editor" && page) {
      const hash = next === "prepare" ? "#prepare" : "#map";
      if (page.location.hash !== hash) page.location.hash = hash;
    }
    show();
  }

  /** The page that says which mode it shows: the app follows it, unless it shows the Editor. */
  addEventListener("message", ({ data, origin, source }) => {
    if (origin !== location.origin) return;
    const from = source === simulated?.contentWindow ? "simulated" : source === real?.contentWindow ? "real" : null;
    if (!from) return;
    if (data?.type === "tet-page-mode" && from === target && (mode !== "editor" || opening)) {
      mode = data.mode === "play" ? "play" : "prepare";
      opening = false;
      show();
    }
    if (from !== "simulated") return;
    if (data?.type === "tet-simulator-ready")
      simulated!.contentWindow!.postMessage({ type: "tet-simulated-game", game: { ...game, kept: kept() } }, location.origin);
    if (data?.type === "tet-simulator-kept")
      try {
        localStorage.setItem(keptKey(), JSON.stringify(data.kept));
      } catch {
        /* Not kept: the next game starts from the scenario alone. */
      }
    if (data?.type === "tet-simulator-again" && game) {
      if (game.session) options.again();
      else simulate(game);
    }
    if (data?.type === "tet-simulator-failed") {
      simulated?.remove();
      simulated = undefined;
      options.status(data.message ?? "", true);
      if (target === "simulated") setMode("editor");
      else show();
    }
  });

  function frame(id: string, src: string) {
    const item = document.createElement("iframe");
    item.id = id;
    item.className = "page";
    item.src = new URL(src, base).href;
    options.stage.append(item);
    return item;
  }

  /** The real root's page, made once: it keeps the root while the app shows something else. */
  async function realPage() {
    if (!real) {
      real = frame("real-devices", "admin/?app");
      show();
    }
    for (let i = 0; i < 600 && !real.contentDocument?.body?.hasAttribute("data-ready"); ++i)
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
    if (mode !== "editor") setMode(mode);
    else show();
  }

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
    simulated = frame("played", "simulator/index.html?mode=service&app" + (next.session ? "&watch" : ""));
    simulated.title = next.name;
    if (target === "simulated") setMode("play");
    else show();
    void openKept(simulated);
  }

  /** Opens the bundle kept for the project on the simulation in `frame`, once its page is ready, if simulated devices are the target. */
  async function openKept(frame: HTMLIFrameElement) {
    if (!localStorage.getItem(bundleKey())) return;
    for (let i = 0; i < 600 && frame === simulated && !(frame.contentDocument?.body?.hasAttribute("data-ready") && pageOf(frame)); ++i)
      await new Promise((done) => setTimeout(done, 100));
    const page = pageOf(frame), source = localStorage.getItem(bundleKey());
    if (frame !== simulated || target !== "simulated" || !page || !source) return;
    localStorage.removeItem(bundleKey());
    setMode("prepare");
    await page.openBundle(source);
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
     * Opens a bundle on the target (docs/setups.md#bundles): the target's page asks, installs its game, takes its setups and makes
     * ready those that were, in Prepare. Simulated devices take it on the root of the simulation that runs; without one, it is kept for
     * the project and opens once a simulation runs, as they have no devices without a scenario. Returns whether it opened now.
     */
    async openBundle(source: string) {
      if (target === "simulated" && !pageOf(simulated)) {
        readBundle(source);
        try {
          localStorage.setItem(bundleKey(), source);
        } catch {
          throw new Error("This bundle is too large to keep until a simulation runs: run a game on simulated devices (▶), then open it.");
        }
        options.status("The bundle opens on the simulated devices once a game runs on them (▶).");
        if (simulated) void openKept(simulated);
        return false;
      }
      const page = target === "real" ? await realPage() : pageOf(simulated);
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
