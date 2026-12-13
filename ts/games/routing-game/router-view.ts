import type { Adapter, AdapterGame, AdapterInput, AdapterValue, GuestRefusal, GuestType } from "../authoring.js";
import { screen } from "./rg-box-screen.js";

/*
 * What the three router classes' device adapters share: a router as they show it, the `generic` one-line render and the
 * `rg_box` screen (docs/screens.md). Each class has its own adapter files, as a device adapter serves one class; they
 * only read their class's fields into a `Router`.
 */

const colours = ["-", "gray", "blue", "purple", "pink", "red", "orange", "yellow", "green", "brown"];
const letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";

/** One colour a router stores: its colour (0 none), its stock and the units per run. */
export interface Store {
  colour: number;
  stock: number;
  amount: number;
}

/** A router as its adapters show it. */
export interface Router {
  role: "source" | "factory" | "sink";
  letter: number;
  inputs: Store[];
  output?: Store;
  /** Storage capacity of each colour, shown only; the sink shows each input against its amount instead. */
  capacity?: number;
  duration: number;
  busy: boolean;
  completed: number;
  /** Trucks that crashed here. */
  crashes: number;
  /** The game's value: the sink completed. */
  won: boolean;
  /** `start`'s guard would hold: not running, and storage holds every input amount. */
  ready: boolean;
  /** The game time `finish` is due, while the process runs. */
  due?: number;
  /** Game time in ms left in the round, while its pause is known (`game.left`). */
  left?: number;
  /** The round's time has run out (RULES.md "Winning"): lost, unless won. */
  over: boolean;
}

/**
 * Whether the round's time ran out: the game time reached the game's `round`, in seconds. The game's params are in
 * every class's tables, so a router's adapter reads it (docs/screens.md).
 */
export function timeUp(game: AdapterGame<unknown>): boolean {
  const length = (game.params as { round?: AdapterValue<number> }).round?.get() ?? 0;
  return length > 0 && game.time.get() >= length * 1000;
}

/** The round's end as shown: the win, else a loss once the time ran out. */
function outcome(router: Router): string | undefined {
  return router.won ? "WON" : router.over ? "LOST" : undefined;
}

/** Whole seconds, as `m:ss`. */
function clock(ms: number): string {
  const seconds = Math.max(0, Math.ceil(ms / 1000));
  return `${Math.floor(seconds / 60)}:${seconds % 60 < 10 ? "0" : ""}${seconds % 60}`;
}

/** Whether `start`'s guard would hold for a router's stores. */
export function ready(busy: number, inputs: readonly Store[]): boolean {
  return busy === 0 && inputs.every(input => input.stock >= input.amount);
}

/** A store against the capacity, or for the sink against what a run needs. */
function shown(router: Router, store: Store): string {
  return `${colours[store.colour]}=${store.stock}/${router.capacity ?? store.amount}`;
}

/** A router's stores: its inputs, then its output. */
function stored(router: Router): Store[] {
  return router.output ? router.inputs.concat(router.output) : router.inputs;
}

/**
 * `generic`: the hardware event `tick` makes `start` while its guard would hold; the render is one text line, with the
 * round's time left while it runs, and its end.
 */
export function lineAdapter(read: () => Router, start: () => AdapterInput): Adapter {
  return {
    on: { tick: () => read().ready ? start() : undefined },
    render(paused) {
      const router = read();
      const stores = stored(router).filter(store => store.colour > 0);
      let line = `${paused ? "paused " : ""}${letters.charAt(router.letter)} ${router.role}`;
      for (const store of stores) line += ` ${shown(router, store)}`;
      line += `${router.busy ? " busy" : " idle"} done=${router.completed}`;
      const left = paused ? undefined : router.left;
      if (left !== undefined) line += ` left=${clock(left)}`;
      const end = outcome(router);
      return end ? `${line} ${end}` : line;
    },
  };
}

/**
 * `rg_box`: the touch screen shows the router's letter, role, stores and process, and the native status bar its letter
 * and the process's remaining seconds, from the rules' due time of `finish`. `tick` is the generic adapter's one-second
 * `handle_tick`; the Start button (`primary`) is a manual attempt of the same `start`, enabled while its guard would
 * hold. The body shows the round's time left while it runs, and its end: the win, or a loss once its time ran out.
 * Details (`secondary`) opens a recipe popup that Close (`back`) closes; neither makes an event. A truck card's tap
 * is one visit, which its onEnter decides; when it is done the screen says what it was and asks for a cue while the card
 * is on the reader: the drop cue for a refused visit, the error cue for a crash (the router's `crashes` grew), the accept
 * cue otherwise.
 */
export function boxAdapter(read: () => Router, start: () => AdapterInput, time: () => number): Adapter {
  let details = false;
  // The last visit's outcome, shown while its card is on the reader, and a number per visit for its cue's id.
  let visit: { text: string; cue: "accept" | "drop" | "error" } | undefined;
  let visits = 0;
  // The router's crashes when it last rendered: a visit that raised them crashed its truck.
  let crashes: number | undefined;

  function visited(refused: GuestRefusal | undefined, crashed: boolean) {
    ++visits;
    if (refused) return { text: "Refused", cue: "drop" as const };
    return crashed ? { text: "Crashed", cue: "error" as const } : { text: "", cue: "accept" as const };
  }

  const attempt = () => read().ready ? start() : undefined;

  return {
    on: {
      tick: attempt,
      // The popup is modal: its buttons replace the main panel's.
      primary: () => details ? undefined : attempt(),
      secondary() { details = true; },
      back() { details = false; },
    },
    render(paused, _now, reason, guestType?: GuestType, _guestId?, guestRefused?: GuestRefusal) {
      const router = read();
      const letter = letters.charAt(router.letter);
      if (reason === "guestDone") visit = visited(guestRefused, crashes !== undefined && router.crashes > crashes);
      else if (guestType === undefined) visit = undefined;
      crashes = router.crashes;

      let body = paused ? "Paused\n" : "";
      for (const store of stored(router)) {
        if (store.colour > 0) body += `${colours[store.colour]}: ${shown(router, store).split("=")[1]}\n`;
      }
      body += router.busy ? "Processing" : "Idle";
      body += `\nCompleted: ${router.completed}`;
      const left = paused ? undefined : router.left;
      if (left !== undefined) body += `\nLeft: ${clock(left)}`;
      if (visit?.text) body += `\n${visit.text}`;
      const end = outcome(router);
      if (end) body += `\n${end === "WON" ? "WON" : "Lost"}`;
      const remaining = router.busy && router.due !== undefined
        ? Math.max(0, Math.ceil((router.due - time()) / 1000)) : undefined;
      // The visit on the reader asks for its cue; else every router asks for the win's, once (its id is the same).
      const sound = visit ? { cue: visit.cue, id: `visit${visits}` }
        : router.won ? { cue: "points" as const, id: "won" } : undefined;
      return screen({
        title: `${letter} / ${router.role}`,
        body,
        status: { label: letter, countdownSeconds: remaining },
        popup: details ? {
          title: `Process / ${router.role}`,
          body: `Duration: ${Math.floor(router.duration / 1000)}s\nInput: ` +
            (router.inputs.map(input => input.amount).join(" + ") || "none") +
            `\nOutput: ${router.output ? router.output.amount : "none"}`,
          buttons: { back: { label: "Close", enabled: !paused } },
        } : undefined,
        sound,
        buttons: {
          primary: { label: router.busy ? "Running" : "Start", enabled: !paused && router.ready },
          secondary: { label: "Details", enabled: !paused },
        },
      });
    },
  };
}
