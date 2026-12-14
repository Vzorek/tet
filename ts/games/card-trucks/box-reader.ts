import { defineAdapter } from "../authoring.js";
import type { box } from "./game.js";

defineAdapter<typeof box>(game => ({
  on: {
    serve: () => game.events.serve(),
    weigh: () => game.events.weigh(),
    count: () => game.events.count(),
    empty: () => game.events.empty(),
  },
  // Trades the box started that failed: they change no state, so only the screen counts them.
  context: { failed: 0 },
  // The served count, and the trades with a truck that failed; the trucks docked, its wares and the cargo it received;
  // then the card on the reader: its id once read, or why
  // it was refused; "done" once its visit finished, when the card may leave. While the organizer prepares the game:
  // the card to prepare.
  render(event, api, ctx) {
    const guest = game.guest.get();
    if (game.provisioning.get()) {
      api.text("prepare " + (guest?.id !== undefined ? String(guest.id) : "-"));
      return;
    }

    if (event.kind === "tradeFailed") ctx.failed += 1;
    const served = String(game.state.local.served.get()) + (ctx.failed ? ` failed ${ctx.failed}` : "") +
      ` docked ${game.state.local.docked.get()} wares ${game.state.local.wares.get()} received ${game.state.local.received.get()}`;
    if (!guest) {
      api.text(served);
      return;
    }

    const shown = guest.refused !== undefined ? guest.refused : guest.id !== undefined ? String(guest.id) : "reading";
    api.text(served + " " + guest.type + " " + shown + (event.kind === "guestDone" ? " done" : ""));
  },
}));
