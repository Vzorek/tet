import type { Adapter, AdapterGame, AdapterInput, AdapterValue } from "../authoring.js";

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
export function lineAdapter(read: () => Router, start: () => AdapterInput, game: AdapterGame<unknown>): Adapter {
  return {
    on: { tick: () => read().ready ? start() : undefined },
    render(_event, api) {
      const paused = game.paused.get();
      const router = read();
      const stores = stored(router).filter(store => store.colour > 0);
      let line = `${paused ? "paused " : ""}${letters.charAt(router.letter)} ${router.role}`;
      for (const store of stores) line += ` ${shown(router, store)}`;
      line += `${router.busy ? " busy" : " idle"} done=${router.completed}`;
      const left = paused ? undefined : router.left;
      if (left !== undefined) line += ` left=${clock(left)}`;
      const end = outcome(router);
      api.text(end ? `${line} ${end}` : line);
    },
  };
}

/**
 * `rg_box`: the touch screen shows the router's letter, role, stores and process, and the native status bar its letter
 * and the process's remaining seconds, from the rules' due time of `finish`. `tick` is the generic adapter's one-second
 * `handle_tick`; the Start button (`primary`) is a manual attempt of the same `start`, enabled while its guard would
 * hold. The body shows the round's time left while it runs, and its end: the win, or a loss once its time ran out.
 * Details (`secondary`) opens a recipe popup that Close (`back`) closes; neither makes an event. A truck card's tap
 * is one visit, which its onEnter decides; when it is done the screen says what it was while the card is on the reader,
 * and plays a cue: the drop cue for a refused visit, the error cue for a crash (the router's `crashes` grew), the accept
 * cue otherwise. The win plays the points cue once.
 */
export function boxAdapter(read: () => Router, start: () => AdapterInput, game: AdapterGame<unknown>):
  Adapter<unknown, "rg_box"> {
  const attempt = () => read().ready ? start() : undefined;

  return {
    // Whether the popup is open; the last visit's outcome, shown while its card is on the reader; the router's
    // crashes when it last rendered, -1 before the first render: a visit that raised them crashed its truck; and
    // whether the win's cue played.
    context: { details: false, visit: "", crashes: -1, cheered: false },
    on: {
      tick: attempt,
      // The popup is modal: its buttons replace the main panel's.
      primary: (_now, _parameters, ctx) => ctx.details ? undefined : attempt(),
      secondary(_now, _parameters, ctx) { ctx.details = true; },
      back(_now, _parameters, ctx) { ctx.details = false; },
    },
    render(event, api, ctx) {
      const paused = game.paused.get();
      const router = read();
      const letter = letters.charAt(router.letter);
      if (event.kind === "guestDone") {
        const crashed = ctx.crashes >= 0 && router.crashes > ctx.crashes;
        ctx.visit = event.guest.refused ? "Refused" : crashed ? "Crashed" : "";
        api.playSound(event.guest.refused ? "drop" : crashed ? "error" : "accept");
      } else if (!game.guest.get()) {
        ctx.visit = "";
      }
      ctx.crashes = router.crashes;

      if (router.won && !ctx.cheered) {
        ctx.cheered = true;
        api.playSound("points");
      }

      let body = paused ? "Paused\n" : "";
      for (const store of stored(router)) {
        if (store.colour > 0) body += `${colours[store.colour]}: ${shown(router, store).split("=")[1]}\n`;
      }
      body += router.busy ? "Processing" : "Idle";
      body += `\nCompleted: ${router.completed}`;
      const left = paused ? undefined : router.left;
      if (left !== undefined) body += `\nLeft: ${clock(left)}`;
      if (ctx.visit) body += `\n${ctx.visit}`;
      const end = outcome(router);
      if (end) body += `\n${end === "WON" ? "WON" : "Lost"}`;
      const remaining = router.busy && router.due !== undefined
        ? Math.max(0, Math.ceil((router.due - game.time.get()) / 1000)) : undefined;

      api.screen.title(`${letter} / ${router.role}`);
      api.screen.body(body);
      api.screen.status(letter, remaining);
      api.screen.button("primary", router.busy ? "Running" : "Start", !paused && router.ready);
      api.screen.button("secondary", "Details", !paused);
      api.screen.button("back", "");
      if (ctx.details) {
        api.screen.popup(`Process / ${router.role}`, `Duration: ${Math.floor(router.duration / 1000)}s\nInput: ` +
          (router.inputs.map(input => input.amount).join(" + ") || "none") +
          `\nOutput: ${router.output ? router.output.amount : "none"}`);
        api.screen.popupButton("back", "Close", !paused);
      } else {
        api.screen.closePopup();
      }

      // The countdown runs on the box's own; a frame a second keeps the body's time left in step.
      return left !== undefined || remaining !== undefined ? 1000 : undefined;
    },
  };
}
