import { defineAdapter } from "../authoring.js";
import type { box } from "./game.js";

// Trades the box started that failed: they change no state, so only the screen counts them.
let failed = 0;

defineAdapter<typeof box>(game => ({
  on: {
    serve: () => game.events.serve(),
    weigh: () => game.events.weigh(),
    count: () => game.events.count(),
    empty: () => game.events.empty(),
  },
  // The served count, and the trades with a truck that failed, then the card on the reader: its id once read, or why
  // it was refused; "done" once its visit finished, when the card may leave.
  render(paused, now, reason, guestType, guestId, guestRefused) {
    if (reason === "tradeFailed") failed += 1;
    const served = String(game.state.served.get()) + (failed ? ` failed ${failed}` : "");
    if (!guestType) return served;
    const shown = guestRefused !== undefined ? guestRefused : guestId !== undefined ? String(guestId) : "reading";
    return served + " " + guestType + " " + shown + (reason === "guestDone" ? " done" : "");
  },
  // While the organizer prepares the game: the card to prepare.
  provisioning(now, reason, guestType, guestId) {
    return "prepare " + (guestId !== undefined ? String(guestId) : "-");
  },
}));
