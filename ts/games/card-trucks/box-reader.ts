import { defineAdapter } from "../authoring.js";
import type { box } from "./game.js";

defineAdapter<typeof box>(game => ({
  on: {
    serve: () => game.events.serve(),
    weigh: () => game.events.weigh(),
    count: () => game.events.count(),
    empty: () => game.events.empty(),
  },
  // The served count, then the card on the reader: its id once read, or why it was refused; "done" once its visit
  // finished, when the card may leave.
  render(paused, now, reason, guestType, guestId, guestRefused) {
    const served = String(game.state.served.get());
    if (!guestType) return served;
    const shown = guestRefused !== undefined ? guestRefused : guestId !== undefined ? String(guestId) : "reading";
    return served + " " + guestType + " " + shown + (reason === "guestDone" ? " done" : "");
  },
  // While the organizer prepares the game: the card to prepare.
  provisioning(now, reason, guestType, guestId) {
    return "prepare " + (guestId !== undefined ? String(guestId) : "-");
  },
}));
